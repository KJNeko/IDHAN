import * as z from "zod";
import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, MetadataValue, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues, URLClassPolicy} from "../packages/sdk/url-class.js";
import {postFileUrls} from "../packages/sdk/urls.js";

const PAGE_SIZE = 50;

const service = {
	name: "Service",
	type: "string"
} as const;

const creatorId = {
	name: "Creator ID",
	type: "string"
} as const;

export const parameters = {
	creator: {
		service,
		creator: creatorId
	},
	post: {
		service,
		creator: creatorId,
		id: {
			name: "Post ID",
			type: "string"
		}
	},
} as const satisfies Record<string, ParameterDefinitions>;

const parserId = "pawchive";

export const urlClasses = [
	{
		id: "pawchive",
		version: 1,
		hosts: [
			"pawchive.pw",
			"kemono.cr",
			"kemono.su"
		],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 1},
		parser: parserId,
		url_patterns: [
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/:service/user/:creator/post/:id"
					}
				]
			},
			{
				name: "Creator",
				type: "gallery",
				generator: "creator",
				patterns: [
					{
						pathname: "/:service/user/:creator"
					}
				]
			},
		],
	},
] as const satisfies readonly (BoundURLClass<typeof parameters> | URLClassPolicy)[];

const dateString = z.string()
.refine(value => !Number.isNaN(Date.parse(value)), "Invalid date")
.transform(value => new Date(value).toISOString());

const creatorPostsSchema = z.array(z.object({id: z.string()}));

const fileSchema = z.object({
	name: z.string().min(1),
	path: z.string().min(1),
});

type File = z.infer<typeof fileSchema>;

const postSchema = z.object({
	title: z.string().nullable().default(null),
	published: dateString.nullable().default(null),
	edited: dateString.nullable().default(null),
	added: dateString.nullable().default(null),
	file: fileSchema.nullish(),
	attachments: z.array(fileSchema).nullish(),
});

async function fetchOk(url: URL, referer: URL | string, description: string): Promise<Response> {
	const response = await fetch(url, {headers: {Referer: String(referer)}});

	if (!response.ok) {
		// An unread body holds its host's connection slot.
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}

	return response;
}

function creatorPath(params: ParameterValues<typeof parameters.creator>): string {
	const {service, creator} = params;
	if (service === "" || creator === "") throw new Error("Service and creator ID must not be empty");

	return `/${encodeURIComponent(service)}/user/${encodeURIComponent(creator)}`;
}

function postUrl(site: URL, params: ParameterValues<typeof parameters.post>): URL {
	if (params.id === "") throw new Error("Post ID must not be empty");

	return new URL(`${creatorPath(params)}/post/${encodeURIComponent(params.id)}`, site);
}

function mediaOrigin(site: URL, configured: string): URL {
	const origin = configured === ""
		? (
			site.hostname === "pawchive.pw"
				? "https://file.pawchive.pw"
				: site.origin
		)
		: configured;
	const url = new URL(origin);

	if (url.protocol !== "https:" && url.protocol !== "http:") {
		throw new Error("Media origin must use HTTP(S)");
	}

	return url;
}

async function importFile(
	session: Session,
	file: File,
	source: URL,
	metadata: Record<string, MetadataValue>,
	configuredOrigin: string,
): Promise<void> {
	const url = new URL(`/data${file.path}`, mediaOrigin(source, configuredOrigin));
	url.searchParams.set("f", file.name);
	await session.import(
		{url: url.href, referer: source.href},
		{
			postedAt: typeof metadata.published === "string" ? Math.floor(Date.parse(metadata.published) / 1000) : undefined,
			filename: file.name,
			urls: postFileUrls(source, url),
			discoveredUrls: [],
			tags: {
				pawchive: [
					`service:${metadata.service}`,
					`creator:${metadata.creatorId}`
				]
			},
			recommendedSubscriptions: [{
				generator: "creator",
				params: {service: String(metadata.service), creator: String(metadata.creatorId)}
			}],
			metadata,
		}
	);
}

@parser(
	{
		id: parserId,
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
	accessor importAttachments = true;

	@option(
		{
			type: "string",
			default: "",
			description: "Optional media origin for this host; blank uses the site's default media location.",
		}
	)
	accessor mediaOrigin = "";

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator("creator", parameters.creator)
	async creator(
		input: GeneratorInput<ParameterValues<typeof parameters.creator>>,
		session: Session
	): Promise<void> {
		const site = new URL(input.domain);
		const path = creatorPath(input.params);
		for (let offset = 0; ; offset += PAGE_SIZE) {
			const url = new URL(`/api/v1${path}`, site);
			url.searchParams.set("o", String(offset));

			const response = await fetchOk(url, new URL(path, site), "Pawchive creator API");
			const posts = creatorPostsSchema.parse(await response.json());

			for (const {id} of posts) {
				await session.queueFollow(
					{
						url: postUrl(
							site,
							{
								...input.params,
								id
							}
						).href
					}
				);
			}

			if (posts.length < PAGE_SIZE) {
				return;
			}
		}
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const source = postUrl(new URL(input.domain), input.params);
		const response = await fetchOk(new URL(`/api/v1${source.pathname}`, source), source, "Pawchive post API");
		const found = postSchema.parse(await response.json());
		const metadata = {
			site: "pawchive",
			service: input.params.service,
			creatorId: input.params.creator,
			postId: input.params.id,
			title: found.title,
			published: found.published,
			edited: found.edited,
			added: found.added,
		};

		const files: { file: File; metadata: Record<string, MetadataValue> }[] =
			found.file ? [{file: found.file, metadata}] : [];
		if (this.importAttachments) {
			for (const [attachment, file] of (found.attachments ?? []).entries()) {
				files.push({file, metadata: {...metadata, attachment}});
			}
		}

		const failures: unknown[] = [];
		for (const entry of files) {
			try {
				await importFile(session, entry.file, source, entry.metadata, this.mediaOrigin);
			} catch (error) {
				failures.push(error);
			}
		}
		if (failures.length > 0)
			throw new AggregateError(failures, `Pawchive file imports failed: ${String(failures[0])}`);
	}
}
