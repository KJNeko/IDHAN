import * as z from "zod";
import {fileHashPattern} from "./routes.js";

const sha256 = z.string().regex(new RegExp(fileHashPattern));

const gallerySchema = z.object({hashes: z.array(sha256)});

const postSchema = z.object({
	hash: sha256,
	ext: z.string(),
	detailed_known_urls: z.array(z.object({normalised_url: z.string()})).nullish(),
	tag_services_to_tags: z.record(z.string(), z.array(z.string())).nullish(),
});

export async function fetchGallery(domain: string, id: string) {
	const url = new URL(`/gallery/${encodeURIComponent(id)}/data.json`, domain);

	const response = await fetch(url);
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`HyShare gallery API returned HTTP ${response.status}`);
	}
	const body = await response.json();
	const {hashes} = gallerySchema.parse(body);
	return {hashes, base: response.url};
}

export async function fetchPost(domain: string, expected: string) {
	const url = new URL(`/view/${expected}/data.json`, domain);

	const response = await fetch(url);
	if (!response.ok) {
		await response.body?.cancel();
		throw new Error(`HyShare post API returned HTTP ${response.status}`);
	}
	const body = await response.json();
	const found = postSchema.parse(body);

	if (found.hash !== expected) {
		throw new Error(`HyShare returned hash ${found.hash} instead of ${expected}`);
	}

	return {found, base: response.url};
}
