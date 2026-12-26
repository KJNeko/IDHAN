import * as z from "zod";

export const PAGE_SIZE = 50;

const creatorPostsSchema = z.array(z.object({id: z.string().min(1)}));

const fileSchema = z.object({
	name: z.string().min(1),
	path: z.string().min(1),
});

const postSchema = z.object({
	published: z.string().transform(Date.parse).pipe(z.number()).transform(ms => Math.floor(ms / 1000)).nullish(),
	file: fileSchema.nullish(),
	attachments: z.array(fileSchema).nullish(),
});

export async function fetchCreatorPage(source: URL, offset: number) {
	const url = new URL(`/api/v1${source.pathname}`, source);
	url.searchParams.set("o", String(offset));

	const response = await fetch(url, {headers: {Referer: source.href}});
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`Pawchive creator API returned HTTP ${response.status}`);
	}
	const body = await response.json();
	return creatorPostsSchema.parse(body);
}

export async function fetchPost(source: URL) {
	const url = new URL(`/api/v1${source.pathname}`, source);

	const response = await fetch(url, {headers: {Referer: source.href}});
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`Pawchive post API returned HTTP ${response.status}`);
	}
	const body = await response.json();
	return postSchema.parse(body);
}
