import type {URLClassPolicy} from "../packages/sdk/url-class.js";

export const urlClasses = [
	{
		id: "twitter",
		version: 1,
		hosts: ["x.com", "twitter.com"],
		sortQueryParameters: true,
		url_patterns: [
			{
				name: "Status page",
				type: "post",
				patterns: [
					// status ID, e.g. https://x.com/example/status/123.
					{pathname: "/:user/status/:id(\\d+)"},
					// Media, e.g. https://x.com/example/status/123/photo/1.
					{pathname: "/:user/status/:id(\\d+)/:rest*"},
				]
			}
		],
	},
	{
		id: "twitter-media",
		version: 1,
		hosts: ["pbs.twimg.com", "video.twimg.com"],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 2},
		url_patterns: [
			{
				name: "Media",
				type: "file",
				// "format" and "name" select the encoding and size, e.g. https://pbs.twimg.com/media/ID?format=jpg&name=orig.
				keepQuery: true,
				patterns: [
					{hostname: "pbs.twimg.com", pathname: "/media/:name"},
					{hostname: "pbs.twimg.com", pathname: "/tweet_video/:name"},
					{hostname: "pbs.twimg.com", pathname: "/tweet_video_thumb/:name"},
					{hostname: "pbs.twimg.com", pathname: "/profile_images/:path*"},
					{hostname: "pbs.twimg.com", pathname: "/profile_banners/:path*"},
					{hostname: "video.twimg.com", pathname: "/tweet_video/:name"},
					{hostname: "video.twimg.com", pathname: "/ext_tw_video/:path*"},
					{hostname: "video.twimg.com", pathname: "/amplify_video/:path*"},
				]
			}
		],
	}
] as const satisfies readonly URLClassPolicy[];
