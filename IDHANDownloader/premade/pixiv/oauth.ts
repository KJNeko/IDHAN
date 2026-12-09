import type {Session} from "../packages/sdk/session.js";
import {OAuthAuthorizationRequired} from "../packages/sdk/oauth.js";
import type {OAuthMetadata} from "../packages/sdk/parser.js";
import * as v from "../packages/sdk/validation.js";
import {type Artwork, checkArtworkId, originalUrl, PixivRateLimitError} from "./api.js";

const origin = "https://app-api.pixiv.net";
export const appReferer = `${origin}/`;
const tokenError = /invalid[_ ]token|access token|oauth process error/i;

const appHeaders = {
	"User-Agent": "PixivIOSApp/7.13.3 (iOS 14.6; iPhone13,2)",
	"App-OS": "ios",
	"App-OS-Version": "14.6",
};

export const oauth: OAuthMetadata = {
	tokenUrl: "https://oauth.secure.pixiv.net/auth/token",
	credentialsHost: "www.pixiv.net",
	defaultClientId: "MOBrBDS8blbauoSck0ZfDbtuzpyT",
	defaultClientSecret: "lsACyCD94FhDUtGTXi3QzcFE2uU1hqtDaKeqrdwj",
	headers: appHeaders,
	tokenParameters: {get_secure_url: "1"},
	responseKey: "response",
	authorization: {
		url: `${origin}/web/v1/login`,
		redirectUri: `${origin}/web/v1/users/auth/pixiv/callback`,
		parameters: {client: "pixiv-android"},
		exchangeParameters: {include_policy: "true"},
		exchangeHeaders: {"User-Agent": "PixivAndroidApp/5.0.234 (Android 11; Pixel 5)"},
		sendState: false,
		sendRedirectUri: false,
		sendClientId: false,
	},
	md5Timestamp: {
		timeHeader: "X-Client-Time",
		hashHeader: "X-Client-Hash",
		salt: "28c1fdd170a5204386cb1313c7077b34f83e4aaf4aa829ce78c231e05b0bae2c",
	},
};

export function mayUseAjax(error: unknown): boolean {
	return !(error instanceof OAuthAuthorizationRequired || error instanceof PixivRateLimitError);
}

export async function tryAppApi<T>(work: Promise<T>): Promise<T | undefined> {
	try {
		return await work;
	} catch (error) {
		if (!mayUseAjax(error)) throw error;
		return undefined;
	}
}

export interface AppArtwork {
	artwork: Artwork;
	files: URL[];
}

async function request(session: Session, url: URL): Promise<Record<string, unknown>> {
	const token = session.secrets.access_token;
	if (typeof token !== "string" || !token.trim()) throw new OAuthAuthorizationRequired();
	const response = await session.request({
		url: url.href,
		responseType: "text",
		allowHttpErrors: true,
		preserveUserAgent: true,
		headers: {...appHeaders, Authorization: `Bearer ${token}`},
	});
	if (response.status === 401) throw new OAuthAuthorizationRequired();
	if (response.status === 429) throw new PixivRateLimitError("Pixiv app API returned HTTP 429");
	if ((response.status === 400 || response.status === 403) && tokenError.test(response.body)) {
		throw new OAuthAuthorizationRequired();
	}
	const body = v.parseJson(response, v.object, "Pixiv app API");
	if (body.error != null) {
		if (tokenError.test(JSON.stringify(body.error))) throw new OAuthAuthorizationRequired();
		throw new Error("Pixiv app API returned an error");
	}
	return body;
}

function readArtwork(value: unknown, label: string): AppArtwork {
	const details = v.object(value, label);
	const author = v.object(details.user, "user");
	const id = v.decimalId(details.id, "id");
	const animated = details.type === "ugoira";
	const pageCount = v.number(details.page_count, "page_count");
	const uploaded = v.nullish(details.create_date, v.postedAt, "create_date");
	const artwork: Artwork = {
		id,
		title: v.string(details.title, "title"),
		author: {
			id: v.id(author.id, "user.id"), name: v.string(author.name, "user.name"),
			account: v.nullish(author.account, v.string, "user.account")
		},
		tags: v.array(details.tags, (tag, path) => v.string(v.object(tag, path).name, `${path}.name`), "tags"),
		uploadedAt: uploaded == null ? null : String(uploaded),
		rating: v.nullish(details.x_restrict, v.numeric, "x_restrict"),
		aiType: v.nullish(details.illust_ai_type, v.numeric, "illust_ai_type"),
		animated,
		pageCount,
		original: null,
	};
	if (animated) return {artwork, files: []};

	// App listings can omit explicit original URLs for unavailable works.
	try {
		const files = pageCount === 1
			? [originalUrl(v.object(details.meta_single_page, "meta_single_page").original_image_url, "original_image_url")]
			: v.array(details.meta_pages, (page, path) => {
				const urls = v.object(v.object(page, path).image_urls, `${path}.image_urls`);
				return originalUrl(urls.original, `${path}.image_urls.original`);
			}, "meta_pages");
		if (files.length === pageCount) return {artwork, files};
	} catch {
		// The web pages endpoint can supply the exact originals.
	}
	return {artwork, files: []};
}

export async function fetchAppArtwork(session: Session, id: string): Promise<AppArtwork> {
	const url = new URL("/v1/illust/detail", origin);
	url.searchParams.set("illust_id", id);
	const result = readArtwork((await request(session, url)).illust, "illust");
	checkArtworkId(result.artwork, id);
	return result;
}

export async function fetchAppArtist(session: Session, artistId: string): Promise<Map<string, AppArtwork>> {
	const first = new URL("/v1/user/illusts", origin);
	first.searchParams.set("user_id", artistId);
	first.searchParams.set("filter", "for_ios");
	const visited = new Set<string>();
	const works = new Map<string, AppArtwork>();
	let url: URL | null = first;
	while (url) {
		if (url.origin !== origin || url.pathname !== first.pathname || url.username || url.password || visited.has(url.href)) {
			throw new Error("Invalid Pixiv artist pagination URL");
		}
		visited.add(url.href);
		const page = await request(session, url);
		for (const work of v.array(page.illusts, readArtwork, "illusts")) {
			if (work.artwork.author.id !== artistId) throw new Error("Pixiv returned work from another artist");
			works.set(work.artwork.id, work);
		}
		url = page.next_url == null ? null : new URL(v.string(page.next_url, "next_url"));
	}
	return works;
}
