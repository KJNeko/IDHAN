import {fetchCreatorPage, fetchPost, PAGE_SIZE} from "./api.js";
import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import {CreatorParams, PostParams} from "./routes.js";

export {urlClasses} from "./routes.js";

function mediaLocation(source: URL, configuredOrigin: string): URL {
	const defaultOrigin = source.hostname === "pawchive.pw" ? "https://file.pawchive.pw" : source.origin;
	const mediaOrigin = new URL(configuredOrigin === "" ? defaultOrigin : configuredOrigin);

	if (mediaOrigin.protocol !== "https:" && mediaOrigin.protocol !== "http:") {
		throw new Error("Media origin must use HTTP(S)");
	}

	return mediaOrigin;
}

@parser(
	{
		id: "pawchive",
		version: 1,
	}
)
export default class Pawchive {
	declare static readonly metadata: ParserMetadata;

	@option(
		{
			type: "boolean",
			default: true,
			description: "Import attachments alongside the main file."
		}
	)
	accessor importAttachments!: boolean;

	@option(
		{
			type: "string",
			default: "",
			description: "Optional media origin for this host; blank uses the site's default media location.",
		}
	)
	accessor mediaOrigin!: string;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator("creator", CreatorParams)
	async creator(
		input: GeneratorInput<CreatorParams>,
		session: Session
	): Promise<void> {
		const site = new URL(input.domain);
		const {service, creator} = input.params;
		if (service === "" || creator === "") throw new Error("Service and creator ID must not be empty");

		const path = `/${encodeURIComponent(service)}/user/${encodeURIComponent(creator)}`;
		const source = new URL(path, site);
		const pages = new Set<string>();
		for (let offset = 0; ; offset += PAGE_SIZE) {
			const posts = await fetchCreatorPage(source, offset);
			const postIds = posts.map(post => post.id);
			const signature = JSON.stringify(postIds);
			if (pages.has(signature)) throw new Error(`Pawchive repeated a page at offset ${offset}`);
			pages.add(signature);

			for (const id of postIds) {
				const postUrl = new URL(`${path}/post/${encodeURIComponent(id)}`, site);
				await session.queueFollow(postUrl);
			}
			if (posts.length < PAGE_SIZE) return;
		}
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const {service, creator, id} = input.params;
		if (service === "" || creator === "") throw new Error("Service and creator ID must not be empty");
		if (id === "") throw new Error("Post ID must not be empty");

		const source = new URL(
			`/${encodeURIComponent(service)}/user/${encodeURIComponent(creator)}/post/${encodeURIComponent(id)}`,
			input.domain
		);
		const found = await fetchPost(source);
		const files = found.file ? [found.file] : [];
		if (this.importAttachments) files.push(...found.attachments ?? []);
		if (!files.length) return;

		const origin = mediaLocation(source, this.mediaOrigin);
		const metadata = {
			postedAt: found.published ?? undefined,
			postUrl: source,
			tags: {pawchive: [`service:${service}`, `creator:${creator}`]},
			recommendedSubscriptions: [{generator: "creator", params: {service, creator}}],
		};

		const failures: unknown[] = [];
		for (const file of files) {
			try {
				const url = new URL(`/data${file.path}`, origin);
				url.searchParams.set("f", file.name);
				await session.import({url, referer: source}, {...metadata, filename: file.name});
			} catch (error) {
				failures.push(error);
			}
		}
		if (failures.length > 0) {
			throw new AggregateError(failures, `Pawchive post ${id} failed to queue ${failures.length} imports. ${String(failures[0])}`);
		}
	}
}
