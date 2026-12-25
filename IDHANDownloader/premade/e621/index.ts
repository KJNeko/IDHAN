import * as z from "zod";
import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues} from "../packages/sdk/url-class.js";
import {collectHttpUrls, filename, postFileUrls} from "../packages/sdk/urls.js";

const PAGE_SIZE = 200;
const NEWEST_POST_KEY = "newestPostId";

export const parameters = {
	search: {
		tags: {
			name: "Tags",
			type: "string",
			optional: true,
			default: ""
		}
	},
	post: {
		// Decimal ID in https://e621.net/posts/123.
		id: {
			name: "Post ID",
			type: "string",
			pattern: "^\\d+$"
		},
	},
	preview: {
		md5: {
			name: "Post MD5",
			type: "string",
			pattern: "^[0-9a-fA-F]{32}$"
		},
	},
} as const satisfies Record<string, ParameterDefinitions>;

const parserId = "e621";

export const urlClasses = [
	{
		id: "e621",
		version: 1,
		hosts: ["e621.net"],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 1, shareSubdomains: true},
		parser: parserId,
		url_patterns: [
			{
				name: "Post Hash",
				type: "post",
				patterns: [
					{pathname: "/posts", query: {md5: ":md5"}},
					{pathname: "/posts/", query: {md5: ":md5"}},
				]
			},
			{
				name: "Tag search",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/posts",
						query: {
							tags: ":tags"
						}
					}
				]
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/posts/:id"
					}
				],
				// The search a post was opened from, e.g. q=wolf in https://e621.net/posts/1?q=wolf.
				removeQuery: ["q"]
			},
		],
	},
	{
		id: "e621-files",
		version: 1,
		hosts: ["static1.e621.net"],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 1},
		parser: parserId,
		url_patterns: [
			{
				name: "Post Preview",
				type: "file",
				generator: "preview",
				patterns: [
					{pathname: "/data/preview/:first([0-9a-fA-F]{2})/:second([0-9a-fA-F]{2})/:md5([0-9a-fA-F]{32}).:ext(jpg|webp)"}
				]
			},
			{
				name: "File",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/data/:path*"}
				]
			},
		],
	}
] as const satisfies readonly BoundURLClass<typeof parameters>[];

// Matches decimal IDs, e.g. 123 in https://e621.net/posts/123.
const decimalId = z.union([
	z.int().nonnegative().transform(String),
	z.string().regex(/^\d+$/)
]);

const dateString = z.string().refine(value => !Number.isNaN(Date.parse(value)), "Invalid date");

const gallerySchema = z.array(z.object({id: decimalId}));

const lookupSchema = z.object({id: decimalId});

const postSchema = z.object({
	id: decimalId,
	files: z.object({
		meta: z.object({
			md5: z.string().nullable().default(null),
			ext: z.string().nullable().default(null),
			size: z.number().nullable().default(null),
		}),
		original: z.object({
			url: z.string().nullish(),
			width: z.number().nullable().default(null),
			height: z.number().nullable().default(null),
		}),
	}),
	tags: z.record(z.string(), z.array(z.string())),
	relationships: z.object({
		parent_id: decimalId.nullable(),
		children: z.array(decimalId),
	}),
	sources: z.array(z.string()).nullish(),
	rating: z.string().nullable().default(null),
	created_at: dateString.nullable().default(null),
	updated_at: z.string().nullable().default(null),
	uploader_id: decimalId.nullable().default(null),
	uploader_name: z.string().nullable().default(null),
	stats: z.object({
		score: z.object({total: z.number()}).nullish(),
		fav_count: z.number().nullish(),
	}).nullish(),
	flags: z.object({deleted: z.boolean().nullish()}).nullish(),
});

type Post = z.infer<typeof postSchema>;

async function fetchOk(url: URL, referer: URL | string, description: string): Promise<Response> {
	const response = await fetch(url, {headers: {Referer: String(referer)}});

	if (!response.ok) {
		// An unread body holds its host's connection slot.
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}

	return response;
}

function postUrl(site: URL, id: string): URL {
	return new URL(`/posts/${id}`, site);
}

const tag_prefixes = new Map<string, string>([
	["general", ""],
	["artist", "creator:"],
	["contributor", "contributor:"],
	["copyright", "copyright:"],
	["character", "character:"],
	["species", "species:"],
	["invalid", "invalid:"],
	["meta", "meta:"],
	["lore", "lore:"],
]);

function tags(post: Post): string[] {
	return Object.entries(post.tags).flatMap(([group, names]) => {
		const prefix = tag_prefixes.get(group) ?? "";
		return names.map(tag => `${prefix}${tag}`);
	});
}

@parser(
	{
		id: parserId,
		version: 1,
	}
)
export default class E621 {
	declare static readonly metadata: ParserMetadata;

	@option(
		{
			type: "boolean",
			default: false,
			description: "Follow the post's parent and children."
		}
	)
	accessor followSiblings = false;

	constructor(private readonly site: DomainContext) {
		applyOptions(this, site.options);
	}

	async configure(): Promise<void> {
		// Preview resolution uses the public hash lookup. The post itself runs on the authenticated site.
		if (new URL(this.site.domain).hostname === "static1.e621.net") return;

		const {username, apiKey} = this.site.secrets;
		if (typeof username !== "string" || username === "" || typeof apiKey !== "string" || apiKey === "") {
			// A thrown string reaches the user without a script stack trace.
			throw "e621 requires the username and apiKey secrets. Configure this hostname via POST /downloader/secrets.";
		}

		await this.site.setBasicAuth(username, apiKey);
	}

	@generator("search", parameters.search)
	async search(
		input: GeneratorInput<ParameterValues<typeof parameters.search>>,
		session: Session
	): Promise<void> {
		const site = new URL(input.domain);
		const postSite = site.hostname === "e621.net" ? new URL("https://e621.net") : site;
		const tags = input.params.tags ?? "";
		const url = new URL("/posts.json", site);
		url.search = new URLSearchParams(
			{
				tags,
				limit: String(PAGE_SIZE)
			}
		).toString();

		const source = new URL("/posts", site);
		source.searchParams.set("tags", tags);

		// A newest-ID cutoff is safe only for the default newest-first search.
		const customOrder = /\border:/i.test(tags);
		const store = customOrder ? undefined : session.subscriptionKv;
		const stored = session.isSubscription ? await store?.get<string>(NEWEST_POST_KEY) : undefined;
		const known = stored === undefined ? undefined : BigInt(stored);
		let newest = known;
		let previousLastId: string | null = null;

		while (true) {
			const response = await fetchOk(url, input.url ?? source, "e621 gallery API");
			const ids = gallerySchema.parse(await response.json()).map(post => post.id);

			if (store) {
				let before = previousLastId === null ? undefined : BigInt(previousLastId);
				for (const id of ids) {
					const postId = BigInt(id);
					if (before !== undefined && postId >= before) {
						throw new Error("e621 search did not return strictly decreasing post IDs");
					}
					before = postId;
					if (newest === undefined || postId > newest) newest = postId;
				}
			}

			let reachedKnown = false;
			for (const id of ids) {
				if (known !== undefined && BigInt(id) <= known) {
					reachedKnown = true;
					break;
				}

				const post = postUrl(postSite, id).href;
				if (session.isSubscription && await session.seenUrl(post)) continue;
				await session.queueFollow({url: post});
			}

			const last = ids.at(-1);
			if (reachedKnown || ids.length < PAGE_SIZE || last === undefined) break;

			if (last === previousLastId) {
				throw new Error(`e621 pagination repeated post ${last}`);
			}

			previousLastId = last;
			url.searchParams.set("page", `b${last}`);
		}

		if (store && newest !== undefined) await store.set(NEWEST_POST_KEY, String(newest));
	}

	@generator("preview", parameters.preview, {urlOnly: true})
	async preview(
		input: GeneratorInput<ParameterValues<typeof parameters.preview>>,
		session: Session
	): Promise<void> {
		const site = new URL("https://e621.net");
		const lookup = new URL("/posts.json", site);
		lookup.searchParams.set("md5", input.params.md5.toLowerCase());

		const response = await fetchOk(lookup, site, "e621 preview post lookup");
		const {id} = lookupSchema.parse(await response.json());
		await session.queueFollow({url: postUrl(site, id).href});
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const id = decimalId.parse(input.params.id);
		const site = new URL(input.domain);
		const source = postUrl(site, id);

		// Extended mode keeps tags grouped by category.
		const api = new URL(`/posts/${id}.json`, site);
		api.searchParams.set("mode", "extended");

		const response = await fetchOk(api, source, "e621 post API");
		const found = postSchema.parse(await response.json());
		const {meta, original} = found.files;

		if (found.id !== id) {
			throw new Error(`e621 returned post ${found.id} instead of ${id}`);
		}


		if (!original.url) {
			if (found.flags?.deleted) {
				throw new Error(`e621 post ${id} was deleted`);
			}

			throw new Error(`Check e621 Auth`
			);
		}

		const file = new URL(original.url, site);

		if (this.followSiblings) {
			const siblings = new Set(found.relationships.children);

			if (found.relationships.parent_id !== null) {
				siblings.add(found.relationships.parent_id);
			}

			siblings.delete(id);

			for (const sibling of siblings) {
				await session.queueFollow(
					{
						url: postUrl(site, sibling).href
					}
				);
			}
		}

		await session.import(
			{url: file.href, referer: source.href},
			{
				filename: filename(file),
				urls: postFileUrls(source, file),
				discoveredUrls: collectHttpUrls(found.sources ?? []),
				tags: {
					e621: tags(found)
				},
				recommendedSubscriptions: (found.tags.artist ?? []).map(name => ({
					generator: "search",
					params: {tags: name}
				})),
				postedAt: found.created_at === null ? undefined : Math.floor(Date.parse(found.created_at) / 1000),
				metadata: {
					site: "e621",
					postId: id,
					md5: meta.md5,
					extension: meta.ext,
					width: original.width,
					height: original.height,
					expectedSize: meta.size,
					rating: found.rating,
					createdAt: found.created_at,
					updatedAt: found.updated_at,
					uploaderId: found.uploader_id,
					uploaderName: found.uploader_name,
					score: found.stats?.score?.total ?? null,
					favorites: found.stats?.fav_count ?? null,
				},
			}
		);
	}
}
