import {parameter} from "../packages/sdk/decorators.js";
import type {BoundURLClass} from "../packages/sdk/url-class.js";

export class SearchParams {
	@parameter({name: "Tags", type: "string", optional: true})
	tags?: string;
}

export class PostParams {
	@parameter({name: "Post ID", type: "string", pattern: "^\\d+$"})
	id!: string;
}

export class PreviewParams {
	@parameter({name: "Post MD5", type: "string", pattern: "^[0-9a-fA-F]{32}$"})
	md5!: string;
}

export const urlClasses = [
	{
		id: "e621",
		version: 1,
		hosts: ["e621.net"],
		requestRate: {requests: 1, seconds: 1, shareSubdomains: true},
		parser: "e621",
		url_patterns: [
			{
				name: "Post Hash",
				type: "post",
				patterns: [
					{pathname: "/posts", query: {md5: ":md5"}},
					{pathname: "/posts/", query: {md5: ":md5"}},
				]
			},
			{
				name: "Tag search",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/posts",
						query: {
							tags: ":tags"
						}
					}
				]
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/posts/:id"
					}
				],
			},
		],
	},
	{
		id: "e621-files",
		version: 1,
		hosts: ["static1.e621.net"],
		requestRate: {requests: 1, seconds: 1},
		parser: "e621",
		url_patterns: [
			{
				name: "Post Preview",
				type: "file",
				generator: "preview",
				patterns: [
					{pathname: "/data/preview/:first([0-9a-fA-F]{2})/:second([0-9a-fA-F]{2})/:md5([0-9a-fA-F]{32}).:ext(jpg|webp)"}
				]
			},
			{
				name: "File",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/data/:path*"}
				]
			},
		],
	}
] as const satisfies readonly BoundURLClass<"search" | "preview" | "post">[];
