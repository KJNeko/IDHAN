import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, QueuedImport, Session} from "../packages/sdk/session.js";
import {SearchParams, PostParams} from "./routes.js";
import {collectHttpUrls, filename} from "../packages/sdk/urls.js";
import {GelbooruApi, type Post, POST_PAGE_SIZE, postTimestamp} from "./api.js";
import {creatorNames, namespacedTags, tagTypes} from "./tags.js";

export {urlClasses} from "./routes.js";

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
			default: true,
			description: "Follows source urls found.",
		}
	)
	accessor followSource!: boolean;

	@option(
		{
			type: "string[]",
			default: [],
			description: "Tags excluded by the site's blacklist cookie.",
		}
	)
	accessor tagBlacklist!: readonly string[];

	private readonly api: GelbooruApi;

	constructor(private readonly site: DomainContext) {
		this.api = new GelbooruApi(site);
		applyOptions(this, site.options);
	}

	async configure(): Promise<void> {
		const blacklist = this.tagBlacklist;


		if (blacklist.length === 0) {
			return;
		}


		await this.site.setCookie("tag_blacklist", encodeURIComponent(blacklist.join(" ")));
	}

	@generator("search", SearchParams)
	async search(
		input: GeneratorInput<SearchParams>,
		session: Session
	): Promise<void> {
		const tags = input.params.tags ?? "";


		console.log(`Searching "${tags}"`);


		const {subscription} = session;
		const stored = subscription?.checkpoint.newestPostId;
		const known = typeof stored === "string" ? BigInt(stored) : undefined;
		let newest = known;
		let before: bigint | undefined;
		let importsFailed = false;


		for (let page = 0; ; ++page) {
			const posts = await this.api.fetchSearchPage(tags, before);
			before = olderPostCursor(posts, before);


			if (page === 0 && posts[0] !== undefined) {
				const first = BigInt(posts[0].id);
				if (newest === undefined || first > newest) newest = first;
			}


			const fresh = known === undefined ? posts : posts.filter(post => BigInt(post.id) > known);
			console.log(`Search "${tags}" page has ${posts.length} posts, importing ${fresh.length}`);


			const pageSucceeded = await this.importPage(session, fresh);
			if (!pageSucceeded) importsFailed = true;


			const lastPage = posts.length < POST_PAGE_SIZE;
			const reachedKnown = fresh.length < posts.length;
			if (lastPage || reachedKnown) break;
		}


		if (subscription && newest !== undefined && !importsFailed) {
			await subscription.setCheckpoint({newestPostId: String(newest)});
		}
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const id = String(input.params.id);


		const post = await this.api.fetchPost(id);
		const types = await tagTypes(session, this.api, post.tags);
		await this.queuePost(session, post, types);
	}

	private async importPage(session: Session, posts: readonly Post[]): Promise<boolean> {
		const names = posts.flatMap(post => post.tags);
		const types = await tagTypes(session, this.api, names);


		const queued: QueuedImport[] = [];
		const failures: unknown[] = [];
		for (const post of posts) {
			try {
				queued.push(await this.queuePost(session, post, types));
			} catch (error) {
				failures.push(error);
			}
		}


		if (failures.length > 0) {
			throw new AggregateError(failures, `Gelbooru failed to queue ${failures.length} imports. ${String(failures[0])}`);
		}


		const results = await Promise.all(queued.map(entry => entry.status()));
		return results.every(result => result.state !== "failed" && result.state !== "canceled");
	}

	private async queuePost(session: Session, post: Post, types: ReadonlyMap<string, number>): Promise<QueuedImport> {
		const creators = creatorNames(post, types);
		const sources = (post.source ?? "").split(/\s+/);
		const urls = collectHttpUrls(sources);


		if (this.followSource) {
			const tags = {gelbooru: creators.map(name => `creator:${name}`)};
			for (const url of urls) await session.queueFollow({url, tags});
		}


		const file = new URL(post.file_url, this.api.site);
		const source = new URL("/index.php", this.api.site);
		source.search = new URLSearchParams({page: "post", s: "view", id: post.id}).toString();


		const annotations = await this.api.fetchAnnotations(post.id);
		const recommendedSubscriptions = creators.map(name => ({
			generator: "search",
			params: {tags: name},
		}));


		return session.import({url: file, referer: source}, {
			postedAt: postTimestamp(post),
			filename: filename(file),
			postUrl: source,
			urls,
			tags: {gelbooru: namespacedTags(post, types)},
			annotations,
			recommendedSubscriptions,
		});
	}
}
