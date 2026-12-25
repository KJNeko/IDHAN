import * as z from "zod";
import {applyOptions, generator, option, parameter, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {URLClassDefinition, URLClassPolicy} from "../packages/sdk/url-class.js";
import {collectHttpUrls, filename} from "../packages/sdk/urls.js";
import type {BasicPost, ExtendedPost} from "./generated/api/index.js";
import {posts_index, posts_show} from "./generated/api/index.js";
import {client} from "./generated/api/client.gen.js";

const PAGE_SIZE = 200;
const NEWEST_POST_KEY = "newestPostId";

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
		type: "string",
		pattern: "^\\d+$"
	})
	id: string = "";
}

class PreviewParams {
	@parameter({
		name: "Post MD5",
		type: "string",
		pattern: "^[0-9a-fA-F]{32}$"
	})
	md5: string = "";
}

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
] as const satisfies readonly (URLClassDefinition | URLClassPolicy)[];

// Matches decimal IDs, e.g. 123 in https://e621.net/posts/123.
const decimalId = z.union([
	z.int().nonnegative().transform(String),
	z.string().regex(/^\d+$/)
]);

const lookupSchema = z.object({id: decimalId});

// The client throws the parsed error body, which does not include the HTTP status.
client.interceptors.error.use((error, response) => {
	if (error instanceof Error || response === undefined) return error;
	return new Error(`e621 API returned HTTP ${response.status}`);
});

async function fetchOk(url: URL, referer: URL, description: string): Promise<Response> {
	const response = await fetch(url, {headers: {Referer: referer.href}});

	if (!response.ok) {
		// An unread body holds its host's connection slot.
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}

	return response;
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

function tags(post: ExtendedPost): string[] {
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

	@generator("search", SearchParams)
	async search(
		input: GeneratorInput<SearchParams>,
		session: Session
	): Promise<void> {
		const site = new URL(input.domain);
		const postSite = site.hostname === "e621.net" ? new URL("https://e621.net") : site;
		const tags = input.params.tags ?? "";
		const source = new URL("/posts", site);
		source.searchParams.set("tags", tags);
		const referer = input.url === undefined ? source : new URL(input.url);

		console.log(`Searching "${tags}"`);

		// A newest-ID cutoff is safe only for the default newest-first search.
		const customOrder = /\border:/i.test(tags);
		const store = customOrder ? undefined : session.subscriptionKv;
		const stored = session.isSubscription ? await store?.get<string>(NEWEST_POST_KEY) : undefined;
		const known = stored === undefined ? undefined : Number(stored);
		let newest = known;
		let previousLastId: number | undefined;

		while (true) {
			const {data} = await posts_index({
				baseUrl: site.origin,
				headers: {Referer: referer.href},
				query: {
					tags,
					limit: PAGE_SIZE,
					mode: "basic",
					...(previousLastId === undefined ? {} : {page: `b${previousLastId}`}),
				},
				throwOnError: true,
			});
			const ids = (data as BasicPost[]).map(post => post.id);
			console.log(`Search "${tags}" page has ${ids.length} posts`);

			if (store) {
				let before = previousLastId;
				for (const id of ids) {
					if (before !== undefined && id >= before) {
						throw new Error("e621 search did not return strictly decreasing post IDs");
					}
					before = id;
					if (newest === undefined || id > newest) newest = id;
				}
			}

			let reachedKnown = false;
			for (const id of ids) {
				if (known !== undefined && id <= known) {
					console.log(`Search "${tags}" reached known post ${known}`);
					reachedKnown = true;
					break;
				}

				const post = new URL(`/posts/${id}`, postSite);
				if (session.isSubscription && await session.seenUrl(post)) continue;
				await session.queueFollow({url: post});
			}

			const last = ids.at(-1);
			if (reachedKnown || ids.length < PAGE_SIZE || last === undefined) break;

			if (last === previousLastId) {
				throw new Error(`e621 pagination repeated post ${last}`);
			}

			previousLastId = last;
		}

		if (store && newest !== undefined) await store.set(NEWEST_POST_KEY, String(newest));
	}

	@generator("preview", PreviewParams, {urlOnly: true})
	async preview(
		input: GeneratorInput<PreviewParams>,
		session: Session
	): Promise<void> {
		const site = new URL("https://e621.net");
		const lookup = new URL("/posts.json", site);
		lookup.searchParams.set("md5", input.params.md5.toLowerCase());

		const response = await fetchOk(lookup, site, "e621 preview post lookup");
		const {id} = lookupSchema.parse(await response.json());
		console.log(`Preview ${input.params.md5} belongs to post ${id}`);
		await session.queueFollow({url: new URL(`/posts/${id}`, site)});
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const id = Number(input.params.id);
		const site = new URL(input.domain);
		const source = new URL(`/posts/${id}`, site);

		const {data} = await posts_show({
			baseUrl: site.origin,
			headers: {Referer: source.href},
			path: {id},
			query: {mode: "extended"},
			throwOnError: true,
		});
		const found = data as ExtendedPost;
		const {original} = found.files;

		if (found.id !== id) {
			throw new Error(`e621 returned post ${found.id} instead of ${id}`);
		}


		if (!original.url) {
			if (found.flags.deleted) {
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
			console.log(`Following ${siblings.size} related posts of post ${id}`);

			for (const sibling of siblings) {
				await session.queueFollow(
					{
						url: new URL(`/posts/${sibling}`, site)
					}
				);
			}
		}

		console.log(`Importing post ${id}`);
		await session.import(
			{url: file, referer: source},
			{
				filename: filename(file),
				postUrl: source,
				urls: collectHttpUrls(found.sources),
				tags: {
					e621: tags(found)
				},
				recommendedSubscriptions: found.tags.artist.map(name => ({
					generator: "search",
					params: {tags: name}
				})),
				postedAt: Math.floor(Date.parse(found.created_at) / 1000),
			}
		);
	}
}
