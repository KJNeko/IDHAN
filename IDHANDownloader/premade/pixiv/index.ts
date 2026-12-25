import {applyOptions, generator, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues} from "../packages/sdk/url-class.js";
import {filename, postFileUrls} from "../packages/sdk/urls.js";
import {
	type Artwork,
	availableOriginal,
	fetchArtistArtworkIds,
	fetchArtworkDetails,
	fetchArtworkPages,
	fetchDirectArtwork,
	fetchUgoiraFile,
	PixivHttpError,
} from "./api.js";

const idParameter = {
	// Decimal ID in https://www.pixiv.net/artworks/123 or https://www.pixiv.net/users/123.
	name: "ID",
	type: "string",
	pattern: "^\\d+$",
} as const;

const localeParameter = {
	// Two-letter locale in https://www.pixiv.net/en/artworks/123.
	name: "Locale",
	type: "string",
	pattern: "^[a-z]{2}$",
	optional: true,
	default: "en",
} as const;

const localizedIdParameters = {id: idParameter, locale: localeParameter} as const;

export const parameters = {
	post: localizedIdParameters,
	user: localizedIdParameters,
	image: {
		path: {
			name: "Original image path",
			type: "string"
		}
	},
} as const satisfies Record<string, ParameterDefinitions>;

const parserId = "pixiv";
const seenArtworksKey = "seenArtworkIds";

const userAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:158.0) Gecko/20100101 Firefox/158.0";

export const urlClasses = [
	{
		id: "pixiv",
		version: 1,
		hosts: ["www.pixiv.net"],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 5},
		userAgent,
		parser: parserId,
		url_patterns: [
			{
				name: "Artwork",
				type: "post",
				generator: "post",
				patterns: [
					{pathname: "/artworks/:id"},
					{pathname: "/:locale([a-z]{2})/artworks/:id"},
				]
			},
			{
				name: "Creator",
				type: "gallery",
				generator: "user",
				patterns: [
					{pathname: "/users/:id"},
					{pathname: "/users/:id/illustrations"},
					{pathname: "/:locale([a-z]{2})/users/:id"},
					{pathname: "/:locale([a-z]{2})/users/:id/illustrations"},
					{pathname: "/:locale([a-z]{2})/users/:id/artworks"},
				]
			},
		],
	},
	{
		id: "pixiv-image",
		version: 1,
		hosts: ["i.pximg.net"],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 5},
		userAgent,
		parser: parserId,
		url_patterns: [
			{
				name: "Original image",
				type: "file",
				generator: "image",
				patterns: [{pathname: "/img-original/:path*"}],
			},
			{
				name: "Image file",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/img-master/:path*"},
					{pathname: "/img-zip-ugoira/:path*"},
				]
			}
		],
	},
] as const satisfies readonly BoundURLClass<typeof parameters>[];

function inputId(params: {
	id: string;
	locale?: string
}): string {
	if (params.locale !== undefined) {
		// Matches the locale in https://www.pixiv.net/en/artworks/123.
		if (!/^[a-z]{2}$/.test(params.locale)) {
			throw new Error("Invalid Pixiv locale");
		}
	}

	// Matches the ID in https://www.pixiv.net/artworks/123.
	if (!/^\d+$/.test(params.id)) {
		throw new Error("Pixiv ID must be a decimal ID");
	}

	return params.id;
}

function artworkPage(id: string, site: string): URL {
	return new URL(`/artworks/${id}`, site);
}

async function artworkFiles(artwork: Artwork, source: URL): Promise<URL[]> {
	if (artwork.animated) {
		return [await fetchUgoiraFile(artwork.id, source)];
	}
	const original = artwork.pageCount === 1 ? availableOriginal(artwork.original) : undefined;
	if (original) return [original];
	return fetchArtworkPages(artwork, source);
}

@parser(
	{
		id: parserId,
		version: 1,
	}
)
export default class Pixiv {
	declare static readonly metadata: ParserMetadata;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator("image", parameters.image)
	async image(
		input: GeneratorInput<ParameterValues<typeof parameters.image>>,
		session: Session
	): Promise<void> {
		const url = new URL(`/img-original/${input.params.path}`, input.domain);
		// Extracts the ID from an original filename, e.g. https://i.pximg.net/img-original/img/123_p0.jpg.
		const match = /^(\d+)/.exec(filename(url));

		if (match === null || match[1] === undefined) {
			throw new Error("Image filename has no Pixiv artwork ID");
		}

		await session.queueFollow({url: artworkPage(match[1], "https://www.pixiv.net").href});
	}

	@generator("user", parameters.user)
	async user(
		input: GeneratorInput<ParameterValues<typeof parameters.user>>,
		session: Session
	): Promise<void> {
		const artistId = inputId(input.params);
		const source = new URL(`/users/${artistId}/illustrations`, input.domain);

		let ids: string[];
		try {
			ids = await fetchArtistArtworkIds(artistId, source);
		} catch (error) {
			if (session.subscription && error instanceof PixivHttpError && error.status === 404) {
				throw session.subscription.dead(`Pixiv artist ${artistId} profile returned HTTP 404`);
			}
			throw error;
		}

		const store = session.subscriptionKv;
		const previous = store && session.isSubscription ? await store.get<string[]>(seenArtworksKey) : undefined;
		const seen = new Set(previous ?? []);

		for (const id of ids) {
			if (seen.has(id)) continue;
			await session.queueFollow({url: artworkPage(id, input.domain).href});
		}

		await store?.set(seenArtworksKey, ids);
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const id = inputId(input.params);
		const source = artworkPage(id, input.domain);

		let artwork: Artwork;
		try {
			artwork = await fetchDirectArtwork(id, source);
		} catch (error) {
			if (error instanceof PixivHttpError && error.status === 429) throw error;
			artwork = await fetchArtworkDetails(id, source);
		}
		const files = await artworkFiles(artwork, source);
		await this.importArtwork(artwork, source, session, files);
	}

	private async importArtwork(
		artwork: Artwork, source: URL, session: Session, files: readonly URL[],
	): Promise<void> {
		const {author} = artwork;
		const tags = [...new Set([
			...artwork.tags,
			`creator:${author.name}`,
			`pixiv id:${author.id}`,
		])];
		const recommendation = {generator: "user", params: {id: author.id}, label: author.name};
		const metadata = {
			site: "pixiv",
			postId: artwork.id,
			pageCount: files.length,
			title: artwork.title,
			authorId: author.id,
			authorName: author.name,
			authorAccount: author.account,
			uploadedAt: artwork.uploadedAt,
			rating: artwork.rating,
			aiType: artwork.aiType,
		};

		const failures: unknown[] = [];
		for (const [page, file] of files.entries()) {
			try {
				await session.import({url: file.href, referer: source.href}, {
					filename: filename(file),
					postedAt: artwork.uploadedAt === null ? undefined : Number(artwork.uploadedAt),
					urls: postFileUrls(source, file),
					discoveredUrls: [],
					tags: {pixiv: tags},
					recommendedSubscriptions: [recommendation],
					metadata: {...metadata, page},
				});
			} catch (error) {
				failures.push(error);
			}
		}
		if (failures.length > 0)
			throw new AggregateError(failures, `Pixiv page imports failed: ${String(failures[0])}`);
	}
}
