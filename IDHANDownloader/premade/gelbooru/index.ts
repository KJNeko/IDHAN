import {decode} from "he";
import * as z from "zod";
import {applyOptions, generator, option, parameter, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, FileImport, FileRequest, QueuedImport, Session} from "../packages/sdk/session.js";
import type {URLClassDefinition, URLClassPolicy} from "../packages/sdk/url-class.js";
import {collectHttpUrls, filename} from "../packages/sdk/urls.js";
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

const namespaces: Readonly<Partial<Record<number, string>>> = {
	1: "creator",
	2: "series",
	3: "copyright",
	4: "character",
	5: "meta",
};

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
		parser: 'gelbooru',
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
				// https://gelbooru.com/index.php?page=post&s=view&id=1&tags=wolf.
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
	const {apiKey, userID} = context.secrets;
	if (typeof apiKey !== "string" || apiKey === "" || typeof userID !== "string" || userID === "") {
		throw "Gelbooru requires the apiKey and userID secrets.";
	}

	return {apiKey, userId: userID};
}

const postSchema = z.object({
	id: z.union([
		z.int().nonnegative().transform(String),
		z.string().regex(decimalId)
	]),
	file_url: z.string().min(1).transform(value => decode(value)),
	source: z.string().transform(value => decode(value)).nullish(),
	tags: z.string().default("").transform(value => decode(value)),
	created_at: z.string().nullish(),
});

type Post = z.infer<typeof postSchema>;

const tagSchema = z.object({
	name: z.string().min(1).transform(value => decode(value)),
	type: z.coerce.number(),
});

type Tag = z.infer<typeof tagSchema>;

const envelopeSchema = z.record(z.string(), z.unknown());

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

async function fetchAnnotations(site: URL, auth: Credentials, id: string): Promise<Annotation[]> {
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

	const response = await fetch(url);
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`Gelbooru note API returned HTTP ${response.status}`);
	}

	const parser = new XMLParser({
		ignoreAttributes: false,
		attributeNamePrefix: "",
		isArray: name => name === "note",
	});
	const result = parser.parse(await response.text()) as Notes;
	const notes = result.notes.note ?? [];

	return notes.map((note): Annotation => ({
		top_left_x: Number(note.x),
		top_left_y: Number(note.y),
		width: Number(note.width),
		height: Number(note.height),
		text: note.body
	}));
}

async function fetchRecords(url: URL, member: "post" | "tag"): Promise<unknown[]> {
	const description = `Gelbooru ${member} API`;
	const response = await fetch(url);
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}

	const text = await response.text();
	if (text.trim() === "") {
		throw new Error(`${description} returned an empty body; check the API key and user ID.`);
	}

	const body: unknown = JSON.parse(text);
	const envelope = body === null || Array.isArray(body) ? null : envelopeSchema.parse(body);

	if (envelope?.success === false || envelope?.error != null) {
		throw new Error(`${description} reported an API error`);
	}

	// The API returns bare arrays, wrapped singletons or arrays, and null or empty envelopes.
	const entries = Array.isArray(body) ? body : envelope?.[member];
	if (entries == null) return [];

	return Array.isArray(entries) ? entries : [entries];
}

async function fetchSearchPage(site: URL, auth: Credentials, tags: string, before: bigint | undefined): Promise<Post[]> {
	const query = before === undefined ? tags : `${tags} id:<${before}`.trim();

	const url = new URL("/index.php", site);
	url.search = new URLSearchParams(
		{
			page: "dapi",
			s: "post",
			q: "index",
			json: "1",
			limit: String(POST_PAGE_SIZE),
			pid: "0",
			tags: query,
			api_key: auth.apiKey,
			user_id: auth.userId,
		}
	).toString();

	return z.array(postSchema).parse(await fetchRecords(url, "post"));
}

async function fetchPost(site: URL, auth: Credentials, id: string): Promise<Post> {
	const url = new URL("/index.php", site);
	url.search = new URLSearchParams(
		{
			page: "dapi",
			s: "post",
			q: "index",
			json: "1",
			id,
			api_key: auth.apiKey,
			user_id: auth.userId,
		}
	).toString();

	const [post] = z.array(postSchema).parse(await fetchRecords(url, "post"));

	if (post === undefined) {
		throw new Error(`Gelbooru has no post ${id}`);
	}

	if (post.id !== id) {
		throw new Error(`Gelbooru returned an unexpected post for ${id}`);
	}

	return post;
}

async function fetchTags(site: URL, auth: Credentials, names: readonly string[]): Promise<Tag[]> {
	const url = new URL("/index.php", site);
	url.search = new URLSearchParams(
		{
			page: "dapi",
			s: "tag",
			q: "index",
			json: "1",
			names: names.join(" "),
			limit: String(TAG_BATCH_SIZE),
			api_key: auth.apiKey,
			user_id: auth.userId,
		}
	).toString();

	return z.array(tagSchema).parse(await fetchRecords(url, "tag"));
}

function postTimestamp(post: Post): number | undefined {
	if (post.created_at == null) return undefined;

	// Matches Gelbooru's source timestamp, for example "Sat Dec 14 04:00:44 -0600 2024".
	const rubyDate = /^[A-Za-z]{3} ([A-Za-z]{3}) (\d{1,2}) (\d{2}:\d{2}:\d{2}) ([+-]\d{2})(\d{2}) (\d{4})$/;
	const match = rubyDate.exec(post.created_at);
	let date = post.created_at;

	if (match !== null) {
		const months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
		const month = months.indexOf(match[1]!);
		if (month === -1) throw new Error("Invalid month in post.created_at");

		date = `${match[6]}-${String(month + 1).padStart(2, "0")}-${match[2]!.padStart(2, "0")}T${match[3]}${match[4]}:${match[5]}`;
	}

	const milliseconds = Date.parse(date);
	if (Number.isNaN(milliseconds)) throw new Error("Invalid date in post.created_at");

	return Math.floor(milliseconds / 1000);
}

function tagNames(post: Post): string[] {
	// Matches whitespace separating tag names, e.g. "cat blue_eyes".
	return post.tags.split(/\s+/).filter(Boolean);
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

	for (const name of new Set(names)) {
		const cached = context.kv.get<number>("tag-type:" + name);

		if (cached === undefined) {
			missing.push(name);
			continue;
		}

		types.set(name, cached);
	}

	for (let index = 0; index < missing.length; index += TAG_BATCH_SIZE) {
		const tags = await fetchTags(site, auth, missing.slice(index, index + TAG_BATCH_SIZE));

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

function sourceUrls(post: Post): URL[] {
	return collectHttpUrls((post.source ?? "").split(SOURCE_SEPARATOR));
}

async function followSources(session: Session, post: Post, types: ReadonlyMap<string, number>): Promise<void> {
	const creators = creatorNames(post, types).map(name => `creator:${name}`);
	const sources = sourceUrls(post);
	if (sources.length > 0) console.log(`Following ${sources.length} sources of post ${post.id}`);

	for (const url of sources) {
		await session.queueFollow({url, tags: {gelbooru: creators}});
	}
}

async function describeImport(
	site: URL,
	auth: Credentials,
	post: Post,
	types: ReadonlyMap<string, number>,
): Promise<{ request: FileRequest; metadata: FileImport }> {
	const file = new URL(post.file_url, site);
	const source = new URL("/index.php", site);
	source.search = new URLSearchParams(
		{
			page: "post",
			s: "view",
			id: post.id
		}
	).toString();

	return {
		request: {url: file, referer: source},
		metadata: {
			postedAt: postTimestamp(post),
			filename: filename(file),
			postUrl: source,
			urls: sourceUrls(post),
			tags: {
				gelbooru: namespacedTags(post, types)
			},
			annotations: await fetchAnnotations(site, auth, post.id),
			recommendedSubscriptions: creatorNames(post, types).map(name => ({
				generator: "search",
				params: {tags: name}
			})),
		}
	};
}

@parser(
	{
		id: 'gelbooru',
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
			description: "Follows source urls found.",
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

		console.log(`Searching "${tags}"`);

		const store = session.subscriptionKv;
		const stored = store && session.isSubscription ? await store.get<string>(NEWEST_POST_KEY) : undefined;
		const known = stored === undefined ? undefined : BigInt(stored);
		let newest = known;
		let before: bigint | undefined;

		for (let page = 0; ; ++page) {
			const posts = await fetchSearchPage(site, auth, tags, before);
			before = olderPostCursor(posts, before);

			if (page === 0 && posts[0] !== undefined) {
				const first = BigInt(posts[0].id);
				if (newest === undefined || first > newest) newest = first;
			}

			const fresh = known === undefined ? posts : posts.filter(post => BigInt(post.id) > known);
			console.log(`Search "${tags}" page has ${posts.length} posts, importing ${fresh.length}`);
			const types = await tagTypes(session, site, auth, fresh.flatMap(tagNames));

			const queued: QueuedImport[] = [];
			const failures: unknown[] = [];
			for (const post of fresh) {
				if (this.followSource) await followSources(session, post, types);

				const {request, metadata} = await describeImport(site, auth, post, types);
				try {
					queued.push(await session.import(request, metadata));
				} catch (error) {
					failures.push(new Error(`Could not queue Gelbooru post ${post.id}: ${String(error)}`, {cause: error}));
				}
			}
			if (failures.length > 0)
				throw new AggregateError(failures, String(failures[0]));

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
		const post = await fetchPost(site, auth, id);
		const types = await tagTypes(session, site, auth, tagNames(post));

		if (this.followSource) await followSources(session, post, types);

		const {request, metadata} = await describeImport(site, auth, post, types);
		console.log(`Importing post ${id}`);
		await session.import(request, metadata);
	}
}
