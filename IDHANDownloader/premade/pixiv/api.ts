import * as z from "zod";

export class PixivHttpError extends Error {
	constructor(label: string, readonly status: number) {
		super(`${label} returned HTTP ${status}`);
	}
}

const decimalId = z.union([z.int().nonnegative().transform(String), z.string().regex(/^\d+$/)]);
const timestamp = z.string().transform(Date.parse).pipe(z.number()).transform(ms => Math.floor(ms / 1000));

const imageOrigin = "https://i.pximg.net";

export interface Artwork {
	id: string;
	author: { id: string; name: string };
	tags: string[];
	uploadedAt?: number;
	animated: boolean;
	pageCount: number;
	original: string | null;
}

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
	author_details: z.object({
		user_id: decimalId,
		user_name: z.string(),
	}),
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
	userId: decimalId,
	userName: z.string(),
	illustType: z.coerce.number().int().min(0).max(2),
	pageCount: z.coerce.number().int().min(1),
	uploadDate: timestamp.nullish(),
	createDate: timestamp.nullish(),
	urls: z.object({original: z.string().nullish()}).nullish(),
	tags: z.union([webTags, z.object({tags: webTags}).transform(value => value.tags)]),
});

const pagesSchema = z.array(z.object({urls: z.object({original: z.string()})}));

const ugoiraSchema = z.object({originalSrc: z.string()});

async function request(url: URL, referer: URL, label: string): Promise<unknown> {
	const response = await fetch(url, {headers: {Referer: referer.href}});
	if (!response.ok) {
		await response.body?.cancel();
		throw new PixivHttpError(label, response.status);
	}
	const json = await response.json();
	const {error, message, body} = envelopeSchema.parse(json);
	if (error) throw new Error(`${label} rejected the request: ${message ?? "unknown error"}`);


	return body;
}

export async function fetchArtistArtworkIds(artistId: string, referer: URL): Promise<string[]> {
	const url = new URL(`/ajax/user/${artistId}/profile/all`, referer);
	const payload = await request(url, referer, "Pixiv artist API");
	const {illusts, manga} = artistSchema.parse(payload);


	const ids = [...(illusts ?? []), ...(manga ?? [])];
	return [...new Set(ids)];
}

function decodeDirectArtwork(value: unknown): Artwork {
	const details = directArtworkSchema.parse(value);
	const author = details.author_details;


	return {
		id: details.id,
		author: {id: author.user_id, name: author.user_name},
		animated: details.ugoira_meta != null || details.illust_type === 2,
		original: details.url_big,
		pageCount: details.page_count ?? 0,
		tags: details.tags ?? [],
		uploadedAt: details.upload_timestamp == null ? undefined : Number(details.upload_timestamp),
	};
}

function decodeWebArtwork(value: unknown): Artwork {
	const details = webArtworkSchema.parse(value);
	const uploaded = details.uploadDate ?? details.createDate;


	return {
		id: details.id,
		author: {id: details.userId, name: details.userName},
		animated: details.illustType === 2,
		original: details.urls?.original ?? null,
		pageCount: details.pageCount,
		tags: details.tags,
		uploadedAt: uploaded ?? undefined,
	};
}

function isMasked(details: Record<string, unknown>): boolean {
	return details.isMasked === true || Boolean(details.maskReason);
}

function checkArtworkId(artwork: Artwork, id: string): Artwork {
	if (artwork.id !== id) throw new Error(`Pixiv returned artwork ${artwork.id} instead of ${id}`);
	return artwork;
}

export async function fetchDirectArtwork(id: string, referer: URL): Promise<Artwork> {
	const url = new URL("/touch/ajax/illust/details", referer);
	url.searchParams.set("illust_id", id);


	const payload = await request(url, referer, "Pixiv artwork API");
	const body = record.parse(payload);
	const details = record.parse(body.illust_details);
	if (details.mask_reason === "login_only") throw new Error(`Pixiv artwork ${id} requires login`);


	const artwork = decodeDirectArtwork(details);
	return checkArtworkId(artwork, id);
}

export async function fetchArtworkDetails(id: string, referer: URL): Promise<Artwork> {
	const url = new URL(`/ajax/illust/${id}`, referer);
	const payload = await request(url, referer, "Pixiv artwork API");
	const details = record.parse(payload);
	if (isMasked(details)) throw new Error(`Pixiv artwork ${id} is restricted`);


	const artwork = decodeWebArtwork(details);
	return checkArtworkId(artwork, id);
}

function isPixivFile(url: URL, directory: string): boolean {
	return url.origin === imageOrigin && !url.username && !url.password && url.pathname.startsWith(directory);
}

function originalUrl(value: string, label: string): URL {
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
	const payload = await request(url, referer, label);
	const pages = pagesSchema.parse(payload);
	const files = pages.map(page => originalUrl(page.urls.original, label));


	if (files.length === 0 || (artwork.pageCount > 0 && files.length !== artwork.pageCount)) {
		throw new Error(`Pixiv artwork ${artwork.id} returned ${files.length} of ${artwork.pageCount} pages`);
	}


	return files;
}

export async function fetchUgoiraFile(id: string, referer: URL): Promise<URL> {
	const label = "Pixiv ugoira API";
	const url = new URL(`/ajax/illust/${id}/ugoira_meta`, referer);
	const payload = await request(url, referer, label);
	const {originalSrc} = ugoiraSchema.parse(payload);
	const file = new URL(originalSrc);


	if (!isPixivFile(file, "/img-zip-ugoira/") || !file.pathname.endsWith(".zip")) {
		throw new Error(`${label} returned an invalid Pixiv frame ZIP URL`);
	}


	return file;
}
