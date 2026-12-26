import {fetchGallery, fetchPost} from "./api.js";
import {discovery, generator, parser} from "../packages/sdk/decorators.js";
import type {DiscoveryInput, DiscoveryResult, GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {Session} from "../packages/sdk/session.js";
import {GalleryParams, PostParams} from "./routes.js";
import {collectHttpUrls} from "../packages/sdk/urls.js";

export {urlClasses} from "./routes.js";

const parserId = "hyshare";

@parser(
	{
		id: parserId,
		version: 1,
	}
)
export default class HyShare {
	declare static readonly metadata: ParserMetadata;

	@generator("gallery", GalleryParams)
	async gallery(
		input: GeneratorInput<GalleryParams>,
		session: Session
	): Promise<void> {
		const {id} = input.params;
		if (id === "") throw new Error("Gallery ID must not be empty");

		const {hashes, base} = await fetchGallery(input.domain, id);
		for (const hash of hashes) {
			await session.queueFollow(new URL(`/view/${hash}`, base));
		}
	}

	@discovery("hyshare")
	async discover(input: DiscoveryInput): Promise<DiscoveryResult | null> {
		const candidate = new URL(input.url);

		if (candidate.protocol !== "http:" && candidate.protocol !== "https:") {
			return null;
		}

		const response = await fetch(new URL("/", candidate));

		if (!response.ok) {
			await response.body?.cancel();
			return null;
		}

		const footerLinkPattern = /href\s*=\s*["']https:\/\/github\.com\/floogulinc\/hyshare\/?["']/i;

		const html = await response.text();
		if (!footerLinkPattern.test(html)) {
			return null;
		}

		return {origin: candidate.origin};
	}

	@generator("post", PostParams)
	async post(
		input: GeneratorInput<PostParams>,
		session: Session
	): Promise<void> {
		const {found, base} = await fetchPost(input.domain, input.params.hash);
		const source = new URL(`/view/${found.hash}`, base);
		const file = new URL(`/file/${found.hash}`, base);
		const knownUrls = (found.detailed_known_urls ?? []).map(entry => entry.normalised_url);
		const tagsByService = found.tag_services_to_tags ?? {};
		const tags = Object.values(tagsByService).flat();

		console.log(`Importing file ${found.hash}`);
		await session.import(
			{url: file, referer: source},
			{
				filename: `${found.hash}${found.ext}`,
				postUrl: source,
				urls: collectHttpUrls(knownUrls),
				tags: {[source.hostname]: tags},
			}
		);
	}
}
