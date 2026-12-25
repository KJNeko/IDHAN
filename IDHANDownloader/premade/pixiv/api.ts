import * as z from "zod";

const imageOrigin = "https://i.pximg.net";

export interface Artwork {
	id: string;
	title: string;
	author: { id: string; name: string; account: string | null };
	tags: string[];
	uploadedAt: string | null;
	rating: number | null;
	aiType: number | null;
	animated: boolean;
	pageCount: number;
	original: string | null;
}

export class PixivHttpError extends Error {
	readonly status: number;

	constructor(label: string, status: number) {
		super(`${label} returned HTTP ${status}`);
		this.status = status;
	}
}

// Matches decimal IDs, e.g. 123 in https://www.pixiv.net/artworks/123.
const decimalId = z.union([
	z.int().nonnegative().transform(String),
	z.string().regex(/^\d+$/)
]);

const dateString = z.string().refine(value => !Number.isNaN(Date.parse(value)), "Invalid date");

const optionalNumber = z.coerce.number().nullable().default(null);

const record = z.record(z.string(), z.unknown());

const envelopeSchema = z.object({
	error: z.boolean(),
	message: z.string().nullish(),
	body: z.unknown(),
});

// A non-empty listing is an object keyed by artwork ID; an empty one is an array.
const artworkIds = z.union([
	z.array(decimalId),
	z.record(z.string().regex(/^\d+$/), z.unknown()).transform(value => Object.keys(value)),
]).nullish();

const artistSchema = z.object({illusts: artworkIds, manga: artworkIds});

const directArtworkSchema = z.object({
	id: decimalId,
	title: z.string(),
	author_details: z.object({
		user_id: decimalId,
		user_name: z.string(),
		user_account: z.string(),
	}),
	x_restrict: optionalNumber,
	ai_type: optionalNumber,
	illust_type: optionalNumber,
	ugoira_meta: record.nullish(),
	url_big: z.string().nullable().default(null),
	page_count: z.coerce.number().nullish(),
	tags: z.array(z.string()).nullish(),
	upload_timestamp: decimalId.nullable().default(null),
});

const webTags = z.array(z.union([
	z.string(),
	z.object({tag: z.string()}).transform(entry => entry.tag),
]));

const webArtworkSchema = z.object({
	id: decimalId,
	title: z.string(),
	userId: decimalId,
	userName: z.string(),
	userAccount: z.string().nullable().default(null),
	xRestrict: optionalNumber,
	aiType: optionalNumber,
	illustType: z.coerce.number().int().min(0).max(2),
	pageCount: z.coerce.number().int().min(1),
	uploadDate: dateString.nullish(),
	createDate: dateString.nullish(),
	urls: z.object({original: z.string().nullish()}).nullish(),
	tags: z.union([webTags, z.object({tags: webTags}).transform(value => value.tags)]),
});

const pagesSchema = z.array(z.object({urls: z.object({original: z.string()})}));

const ugoiraSchema = z.object({originalSrc: z.string()});

async function request(url: URL, referer: URL, label: string): Promise<unknown> {
	const response = await fetch(url, {headers: {Referer: referer.href}});

	// The downloader retries using Retry-After before the parser sees a final 429.
	if (!response.ok) {
		await response.body?.cancel();
		throw new PixivHttpError(label, response.status);
	}

	const {error, message, body} = envelopeSchema.parse(await response.json());
	if (error) throw new Error(`${label} rejected the request: ${message ?? "unknown error"}`);

	return body;
}

export async function fetchArtistArtworkIds(artistId: string, referer: URL): Promise<string[]> {
	const url = new URL(`/ajax/user/${artistId}/profile/all`, referer);
	const {illusts, manga} = artistSchema.parse(await request(url, referer, "Pixiv artist API"));

	return [...new Set([...illusts ?? [], ...manga ?? []])];
}

function decodeDirectArtwork(value: unknown): Artwork {
	const details = directArtworkSchema.parse(value);
	const author = details.author_details;

	return {
		id: details.id,
		title: details.title,
		author: {id: author.user_id, name: author.user_name, account: author.user_account},
		rating: details.x_restrict,
		aiType: details.ai_type,
		animated: details.ugoira_meta != null || details.illust_type === 2,
		original: details.url_big,
		pageCount: details.page_count ?? 0,
		tags: details.tags ?? [],
		uploadedAt: details.upload_timestamp,
	};
}

function decodeWebArtwork(value: unknown): Artwork {
	const details = webArtworkSchema.parse(value);
	const uploaded = details.uploadDate ?? details.createDate;

	return {
		id: details.id,
		title: details.title,
		author: {id: details.userId, name: details.userName, account: details.userAccount},
		rating: details.xRestrict,
		aiType: details.aiType,
		animated: details.illustType === 2,
		original: details.urls?.original ?? null,
		pageCount: details.pageCount,
		tags: details.tags,
		uploadedAt: uploaded == null ? null : String(Math.floor(Date.parse(uploaded) / 1000)),
	};
}

function isMasked(details: Record<string, unknown>): boolean {
	return details.isMasked === true || Boolean(details.maskReason);
}

export function checkArtworkId(artwork: Artwork, id: string): Artwork {
	if (artwork.id !== id) throw new Error(`Pixiv returned artwork ${artwork.id} instead of ${id}`);
	return artwork;
}

export async function fetchDirectArtwork(id: string, referer: URL): Promise<Artwork> {
	const url = new URL("/touch/ajax/illust/details", referer);
	url.searchParams.set("illust_id", id);

	const body = record.parse(await request(url, referer, "Pixiv artwork API"));
	const details = record.parse(body.illust_details);
	if (details.mask_reason === "login_only") throw new Error(`Pixiv artwork ${id} requires login`);

	return checkArtworkId(decodeDirectArtwork(details), id);
}

export async function fetchArtworkDetails(id: string, referer: URL): Promise<Artwork> {
	const url = new URL(`/ajax/illust/${id}`, referer);
	const details = record.parse(await request(url, referer, "Pixiv artwork API"));
	if (isMasked(details)) throw new Error(`Pixiv artwork ${id} is restricted`);

	return checkArtworkId(decodeWebArtwork(details), id);
}

function isPixivFile(url: URL, directory: string): boolean {
	return url.origin === imageOrigin && !url.username && !url.password && url.pathname.startsWith(directory);
}

export function originalUrl(value: string, label: string): URL {
	const url = new URL(value);
	if (!isPixivFile(url, "/img-original/")) throw new Error(`${label} returned an invalid Pixiv original URL`);
	return url;
}

export function availableOriginal(value: string | null): URL | undefined {
	if (!value?.trim()) return undefined;
	try {
		return originalUrl(value, "Pixiv artwork API");
	} catch {
		return undefined;
	}
}

export async function fetchArtworkPages(artwork: Artwork, referer: URL): Promise<URL[]> {
	const label = "Pixiv artwork pages API";
	const url = new URL(`/ajax/illust/${artwork.id}/pages`, referer);
	const pages = pagesSchema.parse(await request(url, referer, label));
	const files = pages.map(page => originalUrl(page.urls.original, label));

	if (files.length === 0 || (artwork.pageCount > 0 && files.length !== artwork.pageCount)) {
		throw new Error(`Pixiv artwork ${artwork.id} returned ${files.length} of ${artwork.pageCount} pages`);
	}

	return files;
}

export async function fetchUgoiraFile(id: string, referer: URL): Promise<URL> {
	const label = "Pixiv ugoira API";
	const url = new URL(`/ajax/illust/${id}/ugoira_meta`, referer);
	const {originalSrc} = ugoiraSchema.parse(await request(url, referer, label));
	const file = new URL(originalSrc);

	if (!isPixivFile(file, "/img-zip-ugoira/") || !file.pathname.endsWith(".zip")) {
		throw new Error(`${label} returned an invalid Pixiv frame ZIP URL`);
	}

	return file;
}
