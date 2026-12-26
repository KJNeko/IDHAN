import {parameter} from "../packages/sdk/decorators.js";
import type {BoundURLClass, URLClassPolicy} from "../packages/sdk/url-class.js";

export class SearchParams {
	@parameter({name: "Tags", type: "string", optional: true})
	tags?: string;
}

export class PostParams {
	@parameter({name: "Post ID", type: "integer", minimum: 1})
	id!: number;
}

export const urlClasses = [
	{
		id: "gelbooru",
		version: 1,
		hosts: [
			{
				host: "gelbooru.com",
				requestRate: {requests: 5, seconds: 1, concurrency: 1},
			},
		],
		requestRate: {requests: 2, seconds: 1},
		parser: 'gelbooru',
		url_patterns: [
			{
				name: "Tag search",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "list",
							tags: ":tags"
						}
					}
				],
			},
			{
				name: "All posts",
				type: "gallery",
				generator: "search",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "list"
						},
					}
				],
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/index.php",
						query: {
							page: "post",
							s: "view",
							id: ":id"
						}
					}
				],
			},
		],
	},
	{
		id: "gelbooru-images",
		version: 1,
		hosts: [
			{
				host: "img4.gelbooru.com",
				requestRate: {requests: 2, seconds: 1, concurrency: 2},
				retry: [{code: 404, count: 3, wait: 10}]
			},
			{host: "img3.gelbooru.com", pointsTo: "img4.gelbooru.com"},
			{host: "img2.gelbooru.com", pointsTo: "img4.gelbooru.com"},
			{host: "img1.gelbooru.com", pointsTo: "img4.gelbooru.com"},
		],
		requestRate: {requests: 2, seconds: 1},
		url_patterns: [
			{
				name: "Image",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/images/:path*"}
				]
			}
		],
	}
] as const satisfies readonly (BoundURLClass<"search" | "post"> | (URLClassPolicy & { parser?: never }))[];
