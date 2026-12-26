import {decode} from "he";
import * as z from "zod";
import type {DomainContext} from "../packages/sdk/session.js";
import {parseAnnotations} from "./annotations.js";

export const POST_PAGE_SIZE = 100;
export const TAG_BATCH_SIZE = 100;

interface Credentials {
	apiKey: string;
	userId: string;
}

function credentials(context: DomainContext): Credentials {
	const {apiKey, userID} = context.secrets;
	if (typeof apiKey !== "string" || apiKey === "" || typeof userID !== "string" || userID === "") {
		throw "Gelbooru requires the apiKey and userID secrets.";
	}

	return {apiKey, userId: userID};
}

const postSchema = z.object({
	id: z.union([z.int().nonnegative().transform(String), z.string().regex(/^\d+$/)]),
	file_url: z.string().min(1).transform(value => decode(value)),
	source: z.string().transform(value => decode(value)).nullish(),
	tags: z.string().default("").transform(value => decode(value).split(/\s+/).filter(Boolean)),
	created_at: z.string().nullish(),
});

export type Post = z.infer<typeof postSchema>;

const tagSchema = z.object({
	name: z.string().min(1).transform(value => decode(value)),
	type: z.coerce.number(),
});

type Tag = z.infer<typeof tagSchema>;

const envelopeSchema = z.record(z.string(), z.unknown());

async function fetchJson(url: URL, description: string) {
	const response = await fetch(url);
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`${description} returned HTTP ${response.status}`);
	}
	const text = await response.text();
	if (text.trim() === "") {
		throw new Error(`${description} returned an empty body. Check the API key and user ID.`);
	}

	const body: unknown = JSON.parse(text);
	if (body === null) return [];
	if (Array.isArray(body)) return body;

	const envelope = envelopeSchema.parse(body);
	if (envelope.success === false || envelope.error != null) {
		throw new Error(`${description} reported an API error`);
	}

	return envelope;
}

// Gelbooru returns a single record, a list or no field.
function asList(value: unknown): unknown[] {
	if (value == null) return [];
	return Array.isArray(value) ? value : [value];
}

async function fetchPosts(url: URL): Promise<Post[]> {
	const body = await fetchJson(url, "Gelbooru post API");
	const posts = Array.isArray(body) ? body : asList(body.post);
	return z.array(postSchema).parse(posts);
}

export class GelbooruApi {
	readonly site: URL;
	private readonly auth: Credentials;

	constructor(context: DomainContext) {
		this.site = new URL(context.domain);
		this.auth = credentials(context);
	}

	async fetchAnnotations(postId: string) {
		// Notes are only available as XML.
		const url = new URL("/index.php", this.site);
		url.search = new URLSearchParams({
			page: "dapi",
			s: "note",
			q: "index",
			post_id: postId,
			api_key: this.auth.apiKey,
			user_id: this.auth.userId,
		}).toString();

		const response = await fetch(url);
		if (!response.ok) {
			await response.body?.cancel();
			throw new Error(`Gelbooru note API returned HTTP ${response.status}`);
		}
		const xml = await response.text();
		return parseAnnotations(xml);
	}

	async fetchSearchPage(tags: string, before?: bigint): Promise<Post[]> {
		// The ID cutoff advances the search while pid stays at zero.
		let query = tags;
		if (before !== undefined) {
			query = `${tags} id:<${before}`.trim();
		}

		const url = new URL("/index.php", this.site);
		url.search = new URLSearchParams({
			page: "dapi",
			s: "post",
			q: "index",
			json: "1",
			tags: query,
			limit: String(POST_PAGE_SIZE),
			pid: "0",
			api_key: this.auth.apiKey,
			user_id: this.auth.userId,
		}).toString();

		return fetchPosts(url);
	}

	async fetchPost(id: string): Promise<Post> {
		const url = new URL("/index.php", this.site);
		url.search = new URLSearchParams({
			page: "dapi",
			s: "post",
			q: "index",
			json: "1",
			id,
			api_key: this.auth.apiKey,
			user_id: this.auth.userId,
		}).toString();

		const [post] = await fetchPosts(url);
		if (!post) throw new Error(`Gelbooru has no post ${id}`);
		if (post.id !== id) throw new Error(`Gelbooru returned an unexpected post for ${id}`);

		return post;
	}

	async fetchTags(names: readonly string[]): Promise<Tag[]> {
		const url = new URL("/index.php", this.site);
		url.search = new URLSearchParams({
			page: "dapi",
			s: "tag",
			q: "index",
			json: "1",
			names: names.join(" "),
			limit: String(TAG_BATCH_SIZE),
			api_key: this.auth.apiKey,
			user_id: this.auth.userId,
		}).toString();

		const body = await fetchJson(url, "Gelbooru tag API");
		const tags = Array.isArray(body) ? body : asList(body.tag);
		return z.array(tagSchema).parse(tags);
	}
}

export function postTimestamp(post: Post): number | undefined {
	if (post.created_at == null) return undefined;

	// Example input: Sat Dec 14 04:00:44 -0600 2024
	const rubyDate = /^[A-Za-z]{3} ([A-Za-z]{3}) (\d{1,2}) (\d{2}:\d{2}:\d{2}) ([+-]\d{2})(\d{2}) (\d{4})$/;
	const match = rubyDate.exec(post.created_at);
	let date = post.created_at;

	if (match !== null) {
		const months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
		const [, monthName, day, time, hours, minutes, year] = match;
		const month = months.indexOf(monthName!);
		if (month === -1) throw new Error("Invalid month in post.created_at");

		const monthNumber = String(month + 1).padStart(2, "0");
		const dayNumber = day!.padStart(2, "0");
		date = `${year}-${monthNumber}-${dayNumber}T${time}${hours}:${minutes}`;
	}

	const milliseconds = Date.parse(date);
	if (!Number.isFinite(milliseconds)) throw new Error("Invalid publication date");
	return Math.floor(milliseconds / 1000);
}
