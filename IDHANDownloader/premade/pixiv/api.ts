import type {Session} from "../packages/sdk/session.js";
import * as v from "../packages/sdk/validation.js";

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

async function request<T>(
	session: Session,
	url: URL,
	referer: URL,
	label: string,
	decode: v.Decoder<T>,
): Promise<T> {
	const response = await session.request({
		url: url.href,
		referer: referer.href,
		responseType: "text",
		allowHttpErrors: true,
	});

	// The downloader retries using Retry-After before the parser sees a final 429.
	if (response.status < 200 || response.status >= 300) throw new PixivHttpError(label, response.status);

	const result = v.parseJson(response, v.object, label);
	const error = v.boolean(result.error, `${label}.error`);
	const message = v.nullish(result.message, v.string, `${label}.message`);
	if (error) throw new Error(`${label} rejected the request: ${message ?? "unknown error"}`);

	return decode(result.body, `${label}.body`);
}

function artworkIds(value: unknown, label: string): string[] {
	if (value == null) return [];
	if (Array.isArray(value)) return v.array(value, v.decimalId, label);
	return Object.keys(v.object(value, label)).map(id => v.decimalId(id, "Artwork ID"));
}

export function fetchArtistArtworkIds(session: Session, artistId: string, referer: URL): Promise<string[]> {
	const url = new URL(`/ajax/user/${artistId}/profile/all`, referer);
	return request(session, url, referer, "Pixiv artist API", (value, label) => {
		const body = v.object(value, label);
		const illustrations = artworkIds(body.illusts, `${label}.illusts`);
		const manga = artworkIds(body.manga, `${label}.manga`);
		return [...new Set([...illustrations, ...manga])];
	});
}

function decodeArtworkMetadata(fields: Record<string, unknown>) {
	return {
		id: v.id(fields.id, "id"),
		title: v.string(fields.title, "title"),
		author: {
			id: v.decimalId(fields.userId, "userId"),
			name: v.string(fields.userName, "userName"),
			account: v.nullish(fields.userAccount, v.string, "userAccount"),
		},
		rating: v.nullish(fields.xRestrict, v.numeric, "xRestrict"),
		aiType: v.nullish(fields.aiType, v.numeric, "aiType"),
	};
}

function decodeDirectArtwork(value: unknown, label: string): Artwork {
	const details = v.object(v.object(value, label).illust_details, `${label}.illust_details`);
	const author = v.object(details.author_details, "author_details");
	const ugoira = v.nullish(details.ugoira_meta, v.object, "ugoira_meta");
	if (details.mask_reason === "login_only") {
		const id = v.id(details.id, "illust_details.id");
		throw new Error(`Pixiv artwork ${id} requires login`);
	}

	const metadata = decodeArtworkMetadata({
		id: details.id,
		title: details.title,
		userId: author.user_id,
		userName: author.user_name,
		userAccount: v.string(author.user_account, "author.user_account"),
		xRestrict: details.x_restrict,
		aiType: details.ai_type,
	});
	const type = details.illust_type;
	return {
		...metadata,
		animated: ugoira !== null || type === 2 || type === "2",
		original: v.nullish(details.url_big, v.string, "url_big"),
		pageCount: Number(v.nullish(details.page_count, v.id, "page_count")),
		tags: details.tags == null ? [] : v.array(details.tags, v.string, "tags"),
		uploadedAt: v.nullish(details.upload_timestamp, v.id, "upload_timestamp"),
	};
}

function decodeWebTags(value: unknown): string[] {
	const tags = Array.isArray(value) ? value : v.object(value, "tags").tags;
	return v.array(tags, (tag, label) => {
		if (typeof tag === "string") return tag;
		return v.string(v.object(tag, label).tag, `${label}.tag`);
	}, "tags");
}

function decodeWebArtwork(details: Record<string, unknown>): Artwork {
	const type = v.numeric(details.illustType, "illustType");
	const pageCount = Number(v.id(details.pageCount, "pageCount"));
	if (![0, 1, 2].includes(type) || !Number.isSafeInteger(pageCount) || pageCount < 1) {
		throw new Error("Invalid Pixiv artwork type or page count");
	}

	const uploaded = v.nullish(details.uploadDate ?? details.createDate, v.postedAt, "upload date");
	const urls = v.nullish(details.urls, v.object, "urls");
	return {
		...decodeArtworkMetadata(details),
		animated: type === 2,
		original: v.nullish(urls?.original, v.string, "urls.original"),
		pageCount,
		tags: decodeWebTags(details.tags),
		uploadedAt: uploaded == null ? null : String(uploaded),
	};
}

function isMasked(details: Record<string, unknown>): boolean {
	return details.isMasked === true || Boolean(details.maskReason);
}

export function checkArtworkId(artwork: Artwork, id: string): Artwork {
	if (artwork.id !== id) throw new Error(`Pixiv returned artwork ${artwork.id} instead of ${id}`);
	return artwork;
}

export function fetchDirectArtwork(session: Session, id: string, referer: URL): Promise<Artwork> {
	const url = new URL("/touch/ajax/illust/details", referer);
	url.searchParams.set("illust_id", id);
	return request(session, url, referer, "Pixiv artwork API", (value, label) =>
		checkArtworkId(decodeDirectArtwork(value, label), id));
}

export function fetchArtworkDetails(session: Session, id: string, referer: URL): Promise<Artwork> {
	const url = new URL(`/ajax/illust/${id}`, referer);
	return request(session, url, referer, "Pixiv artwork API", (value, label) => {
		const body = v.object(value, label);
		if (isMasked(body)) throw new Error(`Pixiv artwork ${id} is restricted`);
		return checkArtworkId(decodeWebArtwork(body), id);
	});
}

function isPixivFile(url: URL, directory: string): boolean {
	return url.origin === imageOrigin && !url.username && !url.password && url.pathname.startsWith(directory);
}

export function originalUrl(value: unknown, label: string): URL {
	const url = new URL(v.nonempty(value, label));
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

export function fetchArtworkPages(session: Session, artwork: Artwork, referer: URL): Promise<URL[]> {
	const url = new URL(`/ajax/illust/${artwork.id}/pages`, referer);
	return request(session, url, referer, "Pixiv artwork pages API", (value, label) => {
		const files = v.array(value, (page, path) => {
			const urls = v.object(v.object(page, path).urls, `${path}.urls`);
			return originalUrl(urls.original, `${path}.urls.original`);
		}, label);

		if (files.length === 0 || (artwork.pageCount > 0 && files.length !== artwork.pageCount)) {
			throw new Error(`Pixiv artwork ${artwork.id} returned ${files.length} of ${artwork.pageCount} pages`);
		}
		return files;
	});
}

export function fetchUgoiraFile(session: Session, id: string, referer: URL): Promise<URL> {
	const url = new URL(`/ajax/illust/${id}/ugoira_meta`, referer);
	return request(session, url, referer, "Pixiv ugoira API", (value, label) => {
		const body = v.object(value, label);
		const file = new URL(v.nonempty(body.originalSrc, `${label}.originalSrc`));
		if (!isPixivFile(file, "/img-zip-ugoira/") || !file.pathname.endsWith(".zip")) {
			throw new Error(`${label} returned an invalid Pixiv frame ZIP URL`);
		}
		return file;
	});
}
