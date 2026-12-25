import * as z from "zod";
import {applyOptions, discovery, generator, parser} from "../packages/sdk/decorators.js";
import type {DiscoveryInput, DiscoveryResult, GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues} from "../packages/sdk/url-class.js";
import {collectHttpUrls} from "../packages/sdk/urls.js";

export const parameters = {
	gallery: {
		id: {
			name: "Gallery ID",
			type: "string"
		}
	},
	post: {
		// SHA-256 in https://share.example/view/e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855.
		hash: {
			name: "File hash",
			type: "string",
			pattern: "^[0-9a-f]{64}$"
		},
	},
} as const satisfies Record<string, ParameterDefinitions>;

const parserId = "hyshare";

export const urlClasses = [
	{
		id: "hyshare",
		version: 1,
		hosts: [],
		sortQueryParameters: true,
		requestRate: false,
		parser: parserId,
		url_patterns: [
			{
				name: "Gallery",
				type: "gallery",
				generator: "gallery",
				patterns: [
					{
						pathname: "/gallery/:id"
					}
				]
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/view/:hash"
					}
				]
			},
			{
				name: "File",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/file/:hash([0-9a-f]{64})"}
				]
			},
		],
	}
] as const satisfies readonly BoundURLClass<typeof parameters>[];

// Matches a lowercase SHA-256, e.g. e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855.
const sha256 = z.string().regex(/^[0-9a-f]{64}$/);

const gallerySchema = z.object({hashes: z.array(sha256)});

const postSchema = z.object({
	hash: sha256,
	ext: z.string(),
	detailed_known_urls: z.array(z.object({normalised_url: z.string()})).nullish(),
	tag_services_to_tags: z.record(z.string(), z.array(z.string())).nullish(),
});

async function fetchOk(url: URL, description: string): Promise<Response> {
	const response = await fetch(url);

	if (!response.ok) {
		// An unread body holds its host's connection slot.
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}

	return response;
}

@parser(
	{
		id: parserId,
		version: 1,
	}
)
export default class HyShare {
	declare static readonly metadata: ParserMetadata;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator("gallery", parameters.gallery)
	async gallery(
		input: GeneratorInput<ParameterValues<typeof parameters.gallery>>,
		session: Session
	): Promise<void> {
		const {id} = input.params;
		if (id === "") throw new Error("Gallery ID must not be empty");

		const response = await fetchOk(
			new URL(`/gallery/${encodeURIComponent(id)}/data.json`, input.domain),
			"HyShare gallery API"
		);
		const {hashes} = gallerySchema.parse(await response.json());
		console.log(`Gallery ${id} has ${hashes.length} files`);

		for (const hash of hashes) {
			await session.queueFollow(
				{
					url: new URL(`/view/${hash}`, response.url)
				}
			);
		}
	}

	@discovery("hyshare")
	async discover(input: DiscoveryInput): Promise<DiscoveryResult | null> {
		const candidate = new URL(input.url);

		if (candidate.protocol !== "http:" && candidate.protocol !== "https:") {
			return null;
		}

		const response = await fetch(new URL("/", candidate));

		// Footer contains the project github link
		const footerLinkPattern = /href\s*=\s*["']https:\/\/github\.com\/floogulinc\/hyshare\/?["']/i;

		if (!footerLinkPattern.test(await response.text())) {
			return null;
		}

		return {origin: candidate.origin};
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const expected = sha256.parse(input.params.hash);
		const response = await fetchOk(new URL(`/view/${expected}/data.json`, input.domain), "HyShare post API");
		const found = postSchema.parse(await response.json());

		if (found.hash !== expected) {
			throw new Error(`HyShare returned hash ${found.hash} instead of ${expected}`);
		}

		const source = new URL(`/view/${found.hash}`, response.url);
		const file = new URL(`/file/${found.hash}`, response.url);
		const knownUrls = (found.detailed_known_urls ?? []).map(entry => entry.normalised_url);
		console.log(`Importing file ${found.hash}`);
		await session.import(
			{url: file, referer: source},
			{
				filename: `${found.hash}${found.ext}`,
				postUrl: source,
				urls: collectHttpUrls(knownUrls),
				tags: {
					[source.hostname]: [...new Set(Object.values(found.tag_services_to_tags ?? {}).flat())]
				},
			}
		);
	}
}
