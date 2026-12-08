import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues, URLClassPolicy} from "../packages/sdk/url-class.js";
import {collectHttpUrls} from "../packages/sdk/urls.js";
import * as v from "../packages/sdk/validation.js";

const PAGE_SIZE = 200;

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
		url_patterns: [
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
] as const satisfies readonly (BoundURLClass<typeof parameters> | URLClassPolicy)[];

function decodeGallery(value: unknown, label: string): string[] {
	return v.array(
		value,
		(entry, path) => v.id(v.object(entry, path).id, `${path}.id`),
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

function tags(post: Post): string[] {
	const result: string[] = [];

	for (const [group, names] of Object.entries(post.tags)) {
		for (const name of names) {

			if (group === "general")
				result.push(name)
			else if (group === "artist")
				result.push(`creator:${name}`)
			else
				result.push(`${group}:${name}`);
		}
	}

	return [...new Set(result)];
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
		const url = new URL("/posts.json", site);
		url.search = new URLSearchParams(
			{
				tags: input.params.tags ?? "",
				limit: String(PAGE_SIZE)
			}
		).toString();

		const source = new URL("/posts", site);
		source.searchParams.set("tags", input.params.tags ?? "");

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

			for (const id of ids) {
				await session.queueFollow(
					{
						url: postUrl(site, id).href
					}
				);
			}

			if (ids.length < PAGE_SIZE) {
				return;
			}

			const last = ids.at(-1);

			if (last === undefined) {
				return;
			}


			if (last === previousLastId) {
				throw new Error(`e621 pagination repeated post ${last}`);
			}

			previousLastId = last;
			url.searchParams.set("page", `b${last}`);
		}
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
