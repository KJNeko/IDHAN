import {parameter} from "../packages/sdk/decorators.js";
import type {BoundURLClass} from "../packages/sdk/url-class.js";

export const fileHashPattern = "^[0-9a-f]{64}$";

export class GalleryParams {
	@parameter({name: "Gallery ID", type: "string"})
	id!: string;
}

export class PostParams {
	@parameter({name: "File hash", type: "string", pattern: fileHashPattern})
	hash!: string;
}

export const urlClasses = [
	{
		id: "hyshare",
		version: 1,
		hosts: [],
		requestRate: false,
		parser: "hyshare",
		url_patterns: [
			{
				name: "Gallery",
				type: "gallery",
				generator: "gallery",
				patterns: [
					{
						pathname: "/gallery/:id"
					}
				]
			},
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/view/:hash"
					}
				]
			},
			{
				name: "File",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/file/:hash([0-9a-f]{64})"}
				]
			},
		],
	}
] as const satisfies readonly BoundURLClass<"gallery" | "post">[];
