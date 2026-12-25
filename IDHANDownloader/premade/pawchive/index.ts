import * as z from "zod";
import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues, URLClassPolicy} from "../packages/sdk/url-class.js";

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
	published: dateString.nullable().default(null),
	file: fileSchema.nullish(),
	attachments: z.array(fileSchema).nullish(),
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

async function importFile(
	session: Session,
	file: File,
	source: URL,
	service: string,
	creator: string,
	published: string | null,
	configuredOrigin: string,
): Promise<void> {
	const defaultOrigin = source.hostname === "pawchive.pw" ? "https://file.pawchive.pw" : source.origin;
	const mediaOrigin = new URL(configuredOrigin === "" ? defaultOrigin : configuredOrigin);

	if (mediaOrigin.protocol !== "https:" && mediaOrigin.protocol !== "http:") {
		throw new Error("Media origin must use HTTP(S)");
	}

	const url = new URL(`/data${file.path}`, mediaOrigin);
	url.searchParams.set("f", file.name);
	await session.import(
		{url, referer: source},
		{
			postedAt: published === null ? undefined : Math.floor(Date.parse(published) / 1000),
			filename: file.name,
			postUrl: source,
			tags: {
				pawchive: [
					`service:${service}`,
					`creator:${creator}`
				]
			},
			recommendedSubscriptions: [{
				generator: "creator",
				params: {service, creator}
			}],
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
		const {service, creator} = input.params;
		if (service === "" || creator === "") throw new Error("Service and creator ID must not be empty");

		const path = `/${encodeURIComponent(service)}/user/${encodeURIComponent(creator)}`;
		for (let offset = 0; ; offset += PAGE_SIZE) {
			const url = new URL(`/api/v1${path}`, site);
			url.searchParams.set("o", String(offset));

			const response = await fetchOk(url, new URL(path, site), "Pawchive creator API");
			const posts = creatorPostsSchema.parse(await response.json());
			console.log(`Creator ${service}/${creator} has ${posts.length} posts at offset ${offset}`);

			for (const {id} of posts) {
				if (id === "") throw new Error("Post ID must not be empty");

				await session.queueFollow({url: new URL(`${path}/post/${encodeURIComponent(id)}`, site)});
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
		const {service, creator, id} = input.params;
		if (service === "" || creator === "") throw new Error("Service and creator ID must not be empty");
		if (id === "") throw new Error("Post ID must not be empty");

		const source = new URL(
			`/${encodeURIComponent(service)}/user/${encodeURIComponent(creator)}/post/${encodeURIComponent(id)}`,
			input.domain
		);
		const response = await fetchOk(new URL(`/api/v1${source.pathname}`, source), source, "Pawchive post API");
		const found = postSchema.parse(await response.json());

		const files: File[] = found.file ? [found.file] : [];
		if (this.importAttachments) files.push(...found.attachments ?? []);

		console.log(`Importing ${files.length} files from post ${service}/${creator}/${id}`);

		const failures: unknown[] = [];
		for (const file of files) {
			try {
				await importFile(session, file, source, service, creator, found.published, this.mediaOrigin);
			} catch (error) {
				failures.push(error);
			}
		}
		if (failures.length > 0)
			throw new AggregateError(failures, `Pawchive file imports failed: ${String(failures[0])}`);
	}
}
