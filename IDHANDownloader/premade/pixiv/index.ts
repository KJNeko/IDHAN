import {applyOptions, generator, option, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {DomainContext, Session} from "../packages/sdk/session.js";
import type {BoundURLClass, ParameterDefinitions, ParameterValues, URLClassPolicy} from "../packages/sdk/url-class.js";
import * as v from "../packages/sdk/validation.js";
import {
	type Artwork,
	availableOriginal,
	fetchArtistArtworkIds,
	fetchArtworkDetails,
	fetchArtworkPages,
	fetchDirectArtwork,
	fetchUgoiraFile,
} from "./api.js";
import {type AppArtwork, appReferer, fetchAppArtist, fetchAppArtwork, mayUseAjax, oauth, tryAppApi} from "./oauth.js";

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
const fileCacheLifetimeSeconds = 30 * 24 * 60 * 60;

const userAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:158.0) Gecko/20100101 Firefox/158.0";

const parserClasses = [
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

const apiHosts = {
	id: "pixiv-api",
	version: 1,
	hosts: ["app-api.pixiv.net", "oauth.secure.pixiv.net"],
	requestRate: {requests: 1, seconds: 5},
} as const satisfies URLClassPolicy;

export const urlClasses = [...parserClasses, apiHosts] as const;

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

	return v.decimalId(params.id, "Pixiv ID");
}

function artworkPage(id: string, site: string): URL {
	return new URL(`/artworks/${id}`, site);
}

async function isArtworkStored(source: URL, session: Session): Promise<boolean> {
	const files = session.kv.get<readonly string[]>(source.href);
	if (!files?.length) return false;

	// Cached URLs can refer to queued or partially imported work.
	for (const file of files) {
		if (!(await session.urlInfo(file)).imported) return false;
	}
	return true;
}

async function artworkFiles(artwork: Artwork, source: URL, session: Session): Promise<URL[]> {
	if (artwork.animated) {
		return [await fetchUgoiraFile(session, artwork.id, source)];
	}
	const original = artwork.pageCount === 1 ? availableOriginal(artwork.original) : undefined;
	if (original) return [original];
	return fetchArtworkPages(session, artwork, source);
}

async function importSource(
	artwork: Artwork, source: URL, session: Session, app?: AppArtwork,
): Promise<{ files: URL[]; referer: string }> {
	if (app?.files.length) return {files: app.files, referer: appReferer};
	return {files: await artworkFiles(artwork, source, session), referer: source.href};
}

@parser(
	{
		id: parserId,
		version: 1,
		oauth,
	}
)
export default class Pixiv {
	declare static readonly metadata: ParserMetadata;

	@option({type: "boolean", default: true, description: "Use the Pixiv OAuth app API."})
	accessor oauth = true;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator("image", parameters.image)
	async image(
		input: GeneratorInput<ParameterValues<typeof parameters.image>>,
		session: Session
	): Promise<void> {
		const url = new URL(`/img-original/${v.nonempty(input.params.path, "Image path")}`, input.domain);
		// Extracts the ID from an original filename, e.g. https://i.pximg.net/img-original/img/123_p0.jpg.
		const match = /^(\d+)/.exec(v.filename(url));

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
		const appWorks = this.oauth ? await tryAppApi(fetchAppArtist(session, artistId)) : undefined;
		const ids = appWorks ? appWorks.keys() : await fetchArtistArtworkIds(session, artistId, source);

		const failures: unknown[] = [];
		for (const id of ids) {
			const post = artworkPage(id, input.domain);
			try {
				if (session.isSubscription && await isArtworkStored(post, session)) continue;

				const app = appWorks?.get(id);
				const artwork = app?.artwork ?? await fetchArtworkDetails(session, id, post);
				const {files, referer} = await importSource(artwork, post, session, app);

				session.kv.set(post.href, files.map(file => file.href), fileCacheLifetimeSeconds);
				await this.importArtwork(artwork, post, session, files, session.isSubscription, referer);
			} catch (error) {
				if (!mayUseAjax(error)) throw error;
				failures.push(error);
			}
		}
		if (failures.length > 0) {
			throw new AggregateError(failures, `${failures.length} Pixiv artworks failed: ${String(failures[0])}`);
		}
	}

	@generator("post", parameters.post)
	async post(
		input: GeneratorInput<ParameterValues<typeof parameters.post>>,
		session: Session
	): Promise<void> {
		const id = inputId(input.params);
		const source = artworkPage(id, input.domain);
		const app = this.oauth ? await tryAppApi(fetchAppArtwork(session, id)) : undefined;
		if (app) {
			const {files, referer} = await importSource(app.artwork, source, session, app);
			await this.importArtwork(app.artwork, source, session, files, false, referer);
			return;
		}

		let artwork: Artwork;
		try {
			artwork = await fetchDirectArtwork(session, id, source);
		} catch (error) {
			if (!mayUseAjax(error)) throw error;
			artwork = await fetchArtworkDetails(session, id, source);
		}
		const files = await artworkFiles(artwork, source, session);
		await this.importArtwork(artwork, source, session, files);
	}

	private async importArtwork(
		artwork: Artwork, source: URL, session: Session, files: readonly URL[], skipStored = false, referer = source.href,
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
				if (skipStored && (await session.urlInfo(file.href)).imported) continue;
				await session.import({url: file.href, referer}, {
					filename: v.filename(file),
					urls: v.postFileUrls(source, file),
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
