import {parameter} from "../packages/sdk/decorators.js";
import type {BoundURLClass} from "../packages/sdk/url-class.js";

export class CreatorParams {
	@parameter({name: "Service", type: "string"})
	service!: string;

	@parameter({name: "Creator ID", type: "string"})
	creator!: string;
}

export class PostParams extends CreatorParams {
	@parameter({name: "Post ID", type: "string"})
	id!: string;
}

export const urlClasses = [
	{
		id: "pawchive",
		version: 1,
		hosts: [
			"pawchive.pw",
			"kemono.cr",
			"kemono.su"
		],
		requestRate: {requests: 1, seconds: 1},
		parser: "pawchive",
		url_patterns: [
			{
				name: "Post",
				type: "post",
				generator: "post",
				patterns: [
					{
						pathname: "/:service/user/:creator/post/:id"
					}
				]
			},
			{
				name: "Creator",
				type: "gallery",
				generator: "creator",
				patterns: [
					{
						pathname: "/:service/user/:creator"
					}
				]
			},
		],
	},
] as const satisfies readonly BoundURLClass<"creator" | "post">[];
