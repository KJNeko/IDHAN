import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues} from "../packages/sdk/url-class.js";
import {collectHttpUrls} from "../packages/sdk/urls.js";
import * as v from "../packages/sdk/validation.js";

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

function decodeGallery(value: unknown, label: string): string[] {
	return v.array(
		value,
		(entry, path) => v.decimalId(v.object(entry, path).id, `${path}.id`),
		label
	);
}

function decodePost(value: unknown, label: string) {
	const post = v.object(value, label);
	const files = v.object(post.files, `${label}.files`);
	const meta = v.object(files.meta, `${label}.files.meta`);
	const original = v.object(files.original, `${label}.files.original`);
	const relationships = v.object(post.relationships, `${label}.relationships`);
	const flags = post.flags == null ? null : v.object(post.flags, `${label}.flags`);
	const stats = post.stats == null ? null : v.object(post.stats, `${label}.stats`);
	const score = stats?.score == null ? null : v.object(stats.score, `${label}.stats.score`);

	return {
		id: v.id(post.id, `${label}.id`),
		file: {
			url: v.nullish(original.url, v.string, "files.original.url"),
			md5: v.nullish(meta.md5, v.string, "files.meta.md5"),
			ext: v.nullish(meta.ext, v.string, "files.meta.ext"),
			width: v.nullish(original.width, v.number, "files.original.width"),
			height: v.nullish(original.height, v.number, "files.original.height"),
			size: v.nullish(meta.size, v.number, "files.meta.size"),
		},
		tags: v.stringMap(post.tags, `${label}.tags`),
		parent: relationships.parent_id === null ? null : v.id(relationships.parent_id, "parent_id"),
		children: v.array(relationships.children, v.id, "children"),
		sources: post.sources == null ? [] : v.array(post.sources, v.string, "sources"),
		rating: v.nullish(post.rating, v.string, "rating"),
		created: v.nullish(post.created_at, v.string, "created_at"),
		updated: v.nullish(post.updated_at, v.string, "updated_at"),
		uploaderId: v.nullish(post.uploader_id, v.id, "uploader_id"),
		uploaderName: v.nullish(post.uploader_name, v.string, "uploader_name"),
		score: score === null ? null : v.number(score.total, "stats.score.total"),
		favorites: v.nullish(stats?.fav_count, v.number, "stats.fav_count"),
		deleted: flags?.deleted === true,
	};
}

type Post = ReturnType<typeof decodePost>;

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

		v.requiredSecrets(this.site.secrets, ["username", "apiKey"]);

		await this.site.setBasicAuth(
			v.nonempty(this.site.secrets.username, "Secrets.username"),
			v.nonempty(this.site.secrets.apiKey, "Secrets.apiKey")
		);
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
		const known = stored === undefined ? undefined : BigInt(v.decimalId(stored, NEWEST_POST_KEY));
		let newest = known;
		let previousLastId: string | null = null;

		while (true) {
			const ids = await v.requestJson(
				session,
				{
					url: url.href,
					responseType: "text",
					referer: input.url ?? source.href,
				},
				decodeGallery,
				"e621 gallery API"
			);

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

		const id = await v.requestJson(
			session,
			{url: lookup.href, responseType: "text", referer: site.href},
			(value, label) => v.decimalId(v.object(value, label).id, `${label}.id`),
			"e621 preview post lookup"
		);
		await session.queueFollow({url: postUrl(site, id).href});
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const id = v.decimalId(input.params.id, "Post ID");
		const site = new URL(input.domain);
		const source = postUrl(site, id);

		// Extended mode keeps tags grouped by category.
		const api = new URL(`/posts/${id}.json`, site);
		api.searchParams.set("mode", "extended");

		const found = await v.requestJson(
			session,
			{
				url: api.href,
				responseType: "text",
				referer: source.href,
			},
			decodePost,
			"e621 post API"
		);

		if (found.id !== id) {
			throw new Error(`e621 returned post ${found.id} instead of ${id}`);
		}


		if (!found.file.url) {
			if (found.deleted) {
				throw new Error(`e621 post ${id} was deleted`);
			}

			throw new Error(
				`e621 withheld the file URL for post ${id}, which it only does for unauthenticated requests. ` +
				`Check the username and apiKey secrets for e621.net.`
			);
		}

		const file = new URL(found.file.url, site);

		if (this.followSiblings) {
			const siblings = new Set(found.children);

			if (found.parent !== null) {
				siblings.add(found.parent);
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
				filename: v.filename(file),
				urls: v.postFileUrls(source, file),
				discoveredUrls: collectHttpUrls(found.sources),
				tags: {
					e621: tags(found)
				},
				recommendedSubscriptions: (found.tags.artist ?? []).map(name => ({
					generator: "search",
					params: {tags: name}
				})),
				postedAt: v.postedAt(found.created, "created_at"),
				metadata: {
					site: "e621",
					postId: id,
					md5: found.file.md5,
					extension: found.file.ext,
					width: found.file.width,
					height: found.file.height,
					expectedSize: found.file.size,
					rating: found.rating,
					createdAt: found.created,
					updatedAt: found.updated,
					uploaderId: found.uploaderId,
					uploaderName: found.uploaderName,
					score: found.score,
					favorites: found.favorites,
				},
			}
		);
	}
}
