import {decode} from "he";
import * as validation from "../packages/sdk/validation.js";
import {applyOptions, generator, option, parameter, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, QueuedImport, Session} from "../packages/sdk/session.js";
import type {URLClassDefinition, URLClassPolicy} from "../packages/sdk/url-class.js";
import {collectHttpUrls} from "../packages/sdk/urls.js";
import {Annotation} from "../packages/sdk/annotations.js";
import {XMLParser} from 'fast-xml-parser';

const POST_PAGE_SIZE = 100;
const TAG_BATCH_SIZE = 100;
const NEWEST_POST_KEY = "newestPostId";

// Matches decimal IDs, e.g. id=123 in https://gelbooru.com/index.php?page=post&s=view&id=123.
const decimalId = /^\d+$/;

class SearchParams {
	@parameter({
		name: "Tags",
		type: "string"
	})
	tags: string = "";
}

class PostParams {
	@parameter({
		name: "Post ID",
		type: "integer",
		minimum: 1,
	})
	id!: number;
}

interface Credentials {
	apiKey: string;
	userId: string;
}

interface Post {
	created_at: unknown;
	id: string;
	file_url: string;
	source: string | null;
	tags: string;
}

interface Tag {
	name: string;
	type: number;
}

const namespaces: Readonly<Partial<Record<number, string>>> = {
	1: "creator",
	2: "series",
	3: "copyright",
	4: "character",
	5: "meta",
};

const parserId = "gelbooru";

// Whitespace between the sources in a post's source field, e.g. the gap in "https://x.com/a/status/1 https://www.pixiv.net/en/artworks/2".
const SOURCE_SEPARATOR = /\s+/;

export const urlClasses = [
	{
		id: "gelbooru",
		version: 1,
		hosts: [
			{
				host: "gelbooru.com",
				requestRate: {requests: 5, seconds: 1, concurrency: 1},
			},
		],
		sortQueryParameters: true,
		requestRate: {requests: 2, seconds: 1},
		parser: parserId,
		url_patterns: [
			{
				name: "Tag search",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "list",
							tags: ":tags"
						}
					}
				],
			},
			{
				name: "All posts",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "list"
						},
					}
				],
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "view",
							id: ":id"
						}
					}
				],
				// The search a post was opened from, e.g. tags=wolf in https://gelbooru.com/index.php?page=post&s=view&id=1&tags=wolf.
				removeQuery: ["tags"],
			},
		],
	},
	{
		id: "gelbooru-images",
		version: 1,
		hosts: [
			{
				host: "img4.gelbooru.com",
				requestRate: {requests: 2, seconds: 1, concurrency: 2},
				retry: [{code: 404, count: 3, wait: 10}]
			},
			{host: "img3.gelbooru.com", pointsTo: "img4.gelbooru.com"},
			{host: "img2.gelbooru.com", pointsTo: "img4.gelbooru.com"},
			{host: "img1.gelbooru.com", pointsTo: "img4.gelbooru.com"},
		],
		requestRate: {requests: 2, seconds: 1},
		url_patterns: [
			{
				name: "Image",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/images/:path*"}
				]
			}
		],
	}
] as const satisfies readonly (URLClassDefinition | URLClassPolicy)[];

function credentials(context: Session): Credentials {
	validation.requiredSecrets(context.secrets, ["apiKey", "userID"]);
	return {
		apiKey: validation.nonempty(context.secrets.apiKey, "Secrets.apiKey"),
		userId: validation.nonempty(context.secrets.userID, "Secrets.userID")
	};
}

type ApiParams = Readonly<Record<string, string>>;

function apiUrl(
	site: URL,
	auth: Credentials,
	section: "post" | "tag",
	params: ApiParams,
): URL {
	const url = new URL("/index.php", site);
	url.search = new URLSearchParams(
		{
			page: "dapi",
			s: section,
			q: "index",
			json: "1",
			...params,
			api_key: auth.apiKey,
			user_id: auth.userId,
		}
	).toString();

	return url;
}

function postUrl(site: URL, id: string): URL {
	const url = new URL("/index.php", site);
	url.search = new URLSearchParams(
		{
			page: "post",
			s: "view",
			id
		}
	).toString();

	return url;
}


function decodePost(record: Record<string, unknown>): Post {
	const id = validation.decimalId(record.id, "post.id");
	const file_url = decode(validation.nonempty(record.file_url, "post.file_url"));
	const source = validation.nullish(record.source, validation.string, "post.source");

	return {
		id,
		file_url,
		source: source === null ? null : decode(source),
		tags: record.tags === undefined ? "" : decode(validation.string(record.tags, "post.tags")),
		created_at: record.created_at,
	};
}

function decodeTag(record: Record<string, unknown>): Tag {
	return {
		name: decode(validation.nonempty(record.name, "tag.name")),
		type: validation.numeric(record.type, "tag.type"),
	};
}

interface Note {
	updated_at: string;
	is_active: string;
	created_at: string;
	version: string;
	post_id: string;
	body: string;
	x: string;
	id: string;
	height: string;
	creator_id: string;
	y: string;
	width: string;
}

interface Notes {
	notes: { note?: Note[] };
}

async function fetchAnnotations(context: Session, site: URL, auth: Credentials, id: string): Promise<Annotation[]> {
	// this API only retardedly gives XML. Not json.
	const url = new URL("/index.php", site);
	//https://gelbooru.com/index.php?page=dapi&s=note&q=index&api_key=<REDACT>&user_id=<REDACT>&post_id=15557316&json=1
	url.search = new URLSearchParams({
		page: "dapi",
		s: "note",
		q: "index",
		post_id: id,
		api_key: auth.apiKey,
		user_id: auth.userId
	}).toString();

	const note_xml = await context.request({
		url: url.href,
		responseType: "text",
	});

	const parser = new XMLParser({
		ignoreAttributes: false,
		attributeNamePrefix: "",
		isArray: name => name === "note",
	});
	const result = parser.parse(note_xml.body) as Notes;
	const notes = result.notes.note ?? [];

	return notes.map((note): Annotation => ({
		top_left_x: Number(note.x),
		top_left_y: Number(note.y),
		width: Number(note.width),
		height: Number(note.height),
		text: note.body
	}));
}

function requestApi(context: Session, site: URL, auth: Credentials, member: "post", params: ApiParams): Promise<Post[]>;
function requestApi(context: Session, site: URL, auth: Credentials, member: "tag", params: ApiParams): Promise<Tag[]>;
async function requestApi(
	context: Session,
	site: URL,
	auth: Credentials,
	member: "post" | "tag",
	params: ApiParams,
): Promise<Post[] | Tag[]> {
	const url = apiUrl(site, auth, member, params);
	const description = `Gelbooru ${member} API`;
	const response = await context.request(
		{
			url: url.href,
			responseType: "text",
		}
	);

	const body = validation.jsonBody(
		response,
		description,
		`${description} returned an empty body; check the API key and user ID.`
	);
	const envelope = body === null || Array.isArray(body) ? null : validation.object(body, description);

	if (envelope?.success === false || envelope?.error != null) {
		throw new Error(`${description} reported an API error`);
	}

	// The API returns bare arrays, wrapped singletons or arrays, and null or empty envelopes.
	const entries = Array.isArray(body) ? body : envelope?.[member];
	if (entries == null) return [];

	const records: unknown[] = Array.isArray(entries) ? entries : [entries];
	return member === "tag"
		? records.map(entry => decodeTag(validation.object(entry, description)))
		: records.map(entry => decodePost(validation.object(entry, description)));
}

function postTimestamp(post: Post): number | undefined {
	if (post.created_at == null) return undefined;

	const raw = validation.string(post.created_at, "post.created_at");
	// Matches Gelbooru's source timestamp, for example "Sat Dec 14 04:00:44 -0600 2024".
	const rubyDate = /^[A-Za-z]{3} ([A-Za-z]{3}) (\d{1,2}) (\d{2}:\d{2}:\d{2}) ([+-]\d{2})(\d{2}) (\d{4})$/;
	const match = rubyDate.exec(raw);

	if (match === null) return validation.postedAt(raw, "post.created_at");

	const months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
	const month = months.indexOf(match[1]!);
	if (month === -1) throw new Error("Invalid month in post.created_at");

	return validation.postedAt(`${match[6]}-${String(month + 1).padStart(2, "0")}-${match[2]!.padStart(2, "0")}T${match[3]}${match[4]}:${match[5]}`, "post.created_at");
}

function tagNames(post: Post): string[] {
	// Matches whitespace separating tag names, e.g. "cat blue_eyes".
	return post.tags.split(/\s+/).filter(Boolean);
}

function postSearchTags(tags: string, before: bigint | undefined): string {
	// Matches whitespace separating search terms, e.g. "cat sort:score".
	const filters = tags.split(/\s+/).filter(term => term !== "" && !term.toLowerCase().startsWith("sort:"));
	filters.push("sort:id:desc");

	if (before !== undefined) {
		filters.push(`id:<${before}`);
	}

	return filters.join(" ");
}

function olderPostCursor(posts: readonly Post[], before: bigint | undefined): bigint | undefined {
	let cursor = before;

	for (const post of posts) {
		const id = BigInt(post.id);

		if (cursor !== undefined && id >= cursor) {
			throw new Error("Gelbooru search did not return strictly decreasing IDs; cannot safely continue pagination");
		}

		cursor = id;
	}

	return cursor;
}

async function tagTypes(
	context: Session,
	site: URL,
	auth: Credentials,
	names: readonly string[],
): Promise<Map<string, number>> {
	const types = new Map<string, number>();
	const missing: string[] = [];

	for (const name of names) {
		const cached = context.kv.get<number>("tag-type:" + name);

		if (cached === undefined) {
			missing.push(name);
			continue;
		}

		types.set(name, cached);
	}

	for (let index = 0; index < missing.length; index += TAG_BATCH_SIZE) {
		const tags = await requestApi(
			context,
			site,
			auth,
			"tag",
			{
				names: missing.slice(index, index + TAG_BATCH_SIZE).join(" "),
				limit: String(TAG_BATCH_SIZE),
			}
		);

		for (const tag of tags) {
			types.set(tag.name, tag.type);
			context.kv.set("tag-type:" + tag.name, tag.type);
		}
	}

	return types;
}

function namespacedTags(post: Post, types: ReadonlyMap<string, number>): string[] {
	return tagNames(post).map(
		(name) => {
			const type = types.get(name);
			const namespace = type === undefined ? undefined : namespaces[type];

			return namespace === undefined ? name : `${namespace}:${name}`;
		}
	);
}

function creatorNames(post: Post, types: ReadonlyMap<string, number>): string[] {
	return tagNames(post).filter(name => types.get(name) === 1);
}

function creatorTags(post: Post, types: ReadonlyMap<string, number>): string[] {
	return creatorNames(post, types).map(name => `creator:${name}`);
}


async function importPosts(
	context: Session,
	site: URL,
	auth: Credentials,
	posts: readonly Post[],
	followSource: boolean,
): Promise<QueuedImport[]> {
	const names = [...new Set(posts.flatMap(tagNames))];
	const types = await tagTypes(
		context,
		site,
		auth,
		names
	);

	const queued: QueuedImport[] = [];
	const failures: unknown[] = [];
	for (const post of posts) {
		const id = post.id;
		const source = postUrl(site, id);
		const file = new URL(post.file_url, site);
		const discoveredUrls = collectHttpUrls((post.source ?? "").split(SOURCE_SEPARATOR));

		if (followSource) {
			for (const url of discoveredUrls) {
				await context.queueFollow(
					{
						url,
						tags: {[parserId]: creatorTags(post, types)}
					}
				);
			}
		}

		const options =
			{
				postedAt: postTimestamp(post),
				filename: validation.filename(file),
				urls: validation.postFileUrls(source, file),
				discoveredUrls,
				tags: {
					[parserId]: namespacedTags(post, types)
				},
				annotations: await fetchAnnotations(context, site, auth, id),
				metadata: {
					site: "gelbooru",
					host: site.hostname,
					postId: id
				},
				recommendedSubscriptions: creatorNames(post, types).map(name => ({
					generator: "search",
					params: {tags: name}
				})),
			} as const;

		try {
			queued.push(await context.import({url: file.href, referer: source.href}, options));
		} catch (error) {
			failures.push(new Error(`Could not queue Gelbooru post ${id}: ${String(error)}`, {cause: error}));
		}
	}
	if (failures.length > 0)
		throw new AggregateError(failures, String(failures[0]));

	return queued;
}

@parser(
	{
		id: parserId,
		version: 1,
		cookies: [
			{
				name: "fringeBenefits",
				value: "yup"
			}
		] as const,
		sensitiveQuery: ["api_key", "user_id"],
	}
)
export default class Gelbooru {
	declare static readonly metadata: ParserMetadata;

	@option(
		{
			type: "boolean",
			default: false,
			description: "Submit a post's source URL back to the parser pipeline.",
		}
	)
	accessor followSource = false;

	@option(
		{
			type: "string[]",
			default: [],
			description: "Tags excluded by the site's blacklist cookie.",
		}
	)
	accessor tagBlacklist: readonly string[] = [];

	constructor(private readonly site: DomainContext) {
		applyOptions(this, site.options);
	}

	async configure(): Promise<void> {
		const blacklist = this.tagBlacklist;

		if (blacklist.length === 0) {
			return;
		}

		await this.site.setCookie("tag_blacklist", encodeURIComponent(blacklist.join("%20")));
	}

	@generator("search", SearchParams)
	async search(
		input: GeneratorInput<SearchParams>,
		session: Session
	): Promise<void> {
		const tags = input.params.tags ?? "";
		const site = new URL(input.domain);
		const auth = credentials(session);

		const store = session.subscriptionKv;
		const stored = store && session.isSubscription ? await store.get<string>(NEWEST_POST_KEY) : undefined;
		const known = stored === undefined ? undefined : BigInt(validation.decimalId(stored, NEWEST_POST_KEY));
		let newest = known;
		let before: bigint | undefined;

		for (let page = 0; ; ++page) {
			const posts = await requestApi(
				session,
				site,
				auth,
				"post",
				{
					limit: String(POST_PAGE_SIZE),
					pid: "0",
					tags: postSearchTags(tags, before),
				}
			);
			before = olderPostCursor(posts, before);

			if (page === 0 && posts[0] !== undefined) {
				const first = BigInt(posts[0].id);
				if (newest === undefined || first > newest) newest = first;
			}

			const fresh = known === undefined ? posts : posts.filter(post => BigInt(post.id) > known);
			const queued = await importPosts(
				session,
				site,
				auth,
				fresh,
				this.followSource
			);

			const lastPage = posts.length < POST_PAGE_SIZE;
			const reachedKnown = fresh.length < posts.length;
			if (lastPage || reachedKnown) break;

			await Promise.all(queued.map(entry => entry.status()));
		}

		if (store && newest !== undefined) await store.set(NEWEST_POST_KEY, String(newest));
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const id = String(input.params.id);

		if (!decimalId.test(id)) {
			throw new Error("Post ID must be a decimal integer");
		}

		const site = new URL(input.domain);
		const auth = credentials(session);
		const posts = await requestApi(session, site, auth, "post", {id});

		if (posts.length === 0) {
			throw new Error(`Gelbooru has no post ${id}`);
		}

		if (posts.some((entry) => entry.id !== id)) {
			throw new Error(`Gelbooru returned an unexpected post for ${id}`);
		}

		await importPosts(
			session,
			site,
			auth,
			posts,
			this.followSource
		);
	}
}
