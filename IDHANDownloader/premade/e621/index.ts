import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import {SearchParams, PreviewParams, PostParams} from "./routes.js";
import {collectHttpUrls, filename} from "../packages/sdk/urls.js";
import type {ExtendedPost} from "./generated/api/index.js";
import {fetchPost, lookupPost, PAGE_SIZE, searchIds} from "./api.js";

export {urlClasses} from "./routes.js";

const tagPrefixes = new Map<string, string>([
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
		const prefix = tagPrefixes.get(group) ?? "";
		return names.map(tag => `${prefix}${tag}`);
	});
}

function validatePageOrder(ids: readonly number[], previousLastId?: number): void {
	let before = previousLastId;
	for (const id of ids) {
		if (before !== undefined && id >= before) {
			throw new Error("e621 search did not return strictly decreasing post IDs");
		}
		before = id;
	}
}

@parser(
	{
		id: "e621",
		version: 1,
	}
)
export default class E621 {
	declare static readonly metadata: ParserMetadata;

	@option(
		{
			type: "boolean",
			default: true,
			description: "Follow the post's parent and children."
		}
	)
	accessor followSiblings!: boolean;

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
		const subscription = customOrder ? undefined : session.subscription;
		const stored = subscription?.checkpoint.newestPostId;
		const known = typeof stored === "string" ? Number(stored) : undefined;
		let newest = known;
		let previousLastId: number | undefined;


		while (true) {
			const ids = await searchIds(site, referer, tags, previousLastId);
			console.log(`Search "${tags}" page has ${ids.length} posts`);


			const last = ids.at(-1);
			if (last === undefined) break;


			if (subscription) {
				validatePageOrder(ids, previousLastId);
				// Strictly decreasing IDs make the first post the newest on the page.
				const first = ids[0];
				if (first !== undefined && (newest === undefined || first > newest)) newest = first;
			}


			let reachedKnown = false;
			for (const id of ids) {
				if (known !== undefined && id <= known) {
					console.log(`Search "${tags}" reached known post ${known}`);
					reachedKnown = true;
					break;
				}


				const post = new URL(`/posts/${id}`, postSite);
				await session.queueFollow(post);
			}


			if (reachedKnown || ids.length < PAGE_SIZE) break;
			if (last === previousLastId) {
				throw new Error(`e621 pagination repeated post ${last}`);
			}


			previousLastId = last;
		}


		if (subscription && newest !== undefined) {
			await subscription.setCheckpoint({newestPostId: String(newest)});
		}
	}

	@generator("preview", PreviewParams, {urlOnly: true})
	async preview(
		input: GeneratorInput<PreviewParams>,
		session: Session
	): Promise<void> {
		const site = new URL("https://e621.net");
		const id = await lookupPost(site, input.params.md5);
		console.log(`Preview ${input.params.md5} belongs to post ${id}`);
		await session.queueFollow(new URL(`/posts/${id}`, site));
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const id = Number(input.params.id);
		if (!Number.isSafeInteger(id)) throw new Error("e621 post ID exceeds the safe integer range");
		const site = new URL(input.domain);
		const source = new URL(`/posts/${id}`, site);


		const found = await fetchPost(source, id);
		const {original} = found.files;
		if (!original.url) {
			if (found.flags.deleted) {
				throw new Error(`e621 post ${id} was deleted`);
			}


			throw new Error(`No original file for e621 post ${id}. Check account permissions.`);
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
				await session.queueFollow(new URL(`/posts/${sibling}`, site));
			}
		}


		const recommendedSubscriptions = found.tags.artist.map(name => ({
			generator: "search",
			params: {tags: name},
		}));


		console.log(`Importing post ${id}`);
		const createdAt = Date.parse(found.created_at);
		if (!Number.isFinite(createdAt)) throw new Error("Invalid publication date");


		await session.import(
			{url: file, referer: source},
			{
				filename: filename(file),
				postUrl: source,
				urls: collectHttpUrls(found.sources),
				tags: {
					e621: tags(found)
				},
				recommendedSubscriptions,
				postedAt: Math.floor(createdAt / 1000),
			}
		);
	}
}
