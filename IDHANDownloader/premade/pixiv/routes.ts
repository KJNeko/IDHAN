import {parameter} from "../packages/sdk/decorators.js";
import type {BoundURLClass} from "../packages/sdk/url-class.js";

const userAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:158.0) Gecko/20100101 Firefox/158.0";

export class LocalizedIdParams {
	@parameter({name: "ID", type: "string", pattern: "^\\d+$"})
	id!: string;

	@parameter({name: "Locale", type: "string", pattern: "^[a-z]{2}$", optional: true})
	locale = "en";
}

export class ImageParams {
	@parameter({name: "Original image path", type: "string"})
	path!: string;
}

export const urlClasses = [
	{
		id: "pixiv",
		version: 1,
		hosts: ["www.pixiv.net"],
		requestRate: {requests: 1, seconds: 5},
		userAgent,
		parser: "pixiv",
		url_patterns: [
			{
				name: "Artwork",
				type: "post",
				generator: "post",
				patterns: [
					{pathname: "/artworks/:id"},
					{pathname: "/:locale([a-z]{2})/artworks/:id"},
				]
			},
			{
				name: "Creator",
				type: "gallery",
				generator: "user",
				patterns: [
					{pathname: "/users/:id"},
					{pathname: "/users/:id/illustrations"},
					{pathname: "/users/:id/artworks"},
					{pathname: "/:locale([a-z]{2})/users/:id"},
					{pathname: "/:locale([a-z]{2})/users/:id/illustrations"},
					{pathname: "/:locale([a-z]{2})/users/:id/artworks"},
				]
			},
		],
	},
	{
		id: "pixiv-image",
		version: 1,
		hosts: ["i.pximg.net"],
		requestRate: {requests: 1, seconds: 5},
		userAgent,
		parser: "pixiv",
		url_patterns: [
			{
				name: "Original image",
				type: "file",
				generator: "image",
				patterns: [{pathname: "/img-original/:path*"}],
			},
			{
				name: "Image file",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/img-master/:path*"},
					{pathname: "/img-zip-ugoira/:path*"},
				]
			}
		],
	},
] as const satisfies readonly BoundURLClass<"image" | "user" | "post">[];
