import * as z from "zod";
import {
	posts_index,
	posts_show,
	type ExtendedPost,
	type PostsIndexData,
	type PostsShowResponse
} from "./generated/api/index.js";
import {client} from "./generated/api/client.gen.js";

export const PAGE_SIZE = 200;

const searchSchema = z.array(z.object({id: z.int().positive()}));
const lookupSchema = z.object({
	id: z.union([z.int().nonnegative().transform(String), z.string().regex(/^\d+$/)]),
});

client.interceptors.error.use((error, response) => {
	if (error instanceof Error || response === undefined) return error;
	return new Error(`e621 API returned HTTP ${response.status}`);
});

export async function searchIds(site: URL, referer: URL, tags: string, before?: number): Promise<number[]> {
	const query: PostsIndexData["query"] = {tags, limit: PAGE_SIZE, mode: "basic"};
	if (before !== undefined) {
		query.page = `b${before}`;
	}

	const {data} = await posts_index({
		baseUrl: site.origin,
		headers: {Referer: referer.href},
		query,
		throwOnError: true,
	});

	const posts = searchSchema.parse(data);
	return posts.map(post => post.id);
}

export async function lookupPost(site: URL, md5: string): Promise<string> {
	const {data} = await posts_index({
		baseUrl: site.origin,
		headers: {Referer: site.href},
		query: {md5: md5.toLowerCase()},
		throwOnError: true,
	});

	const post = lookupSchema.parse(data);
	return post.id;
}

function isExtendedPost(post: PostsShowResponse): post is ExtendedPost {
	return "files" in post && "relationships" in post && !Array.isArray(post.tags) && Array.isArray(post.tags.artist);
}

export async function fetchPost(source: URL, id: number): Promise<ExtendedPost> {
	const {data} = await posts_show({
		baseUrl: source.origin,
		headers: {Referer: source.href},
		path: {id},
		query: {mode: "extended"},
		throwOnError: true,
	});
	if (!data || !isExtendedPost(data)) {
		throw new Error("Expected an extended e621 post");
	}
	if (data.id !== id) throw new Error(`e621 returned post ${data.id} instead of ${id}`);
	return data;
}
