import type {URLClassPolicy} from "../packages/sdk/url-class.js";

export const urlClasses = [
	{
		id: "twitter",
		version: 1,
		hosts: ["x.com", "twitter.com"],
		url_patterns: [
			{
				name: "Status page",
				type: "post",
				patterns: [
					{pathname: "/:user/status/:id(\\d+)"},
					{pathname: "/:user/status/:id(\\d+)/:rest*"},
				]
			}
		],
	},
	{
		id: "twitter-media",
		version: 1,
		hosts: ["pbs.twimg.com", "video.twimg.com"],
		requestRate: {requests: 1, seconds: 2},
		url_patterns: [
			{
				name: "Media",
				type: "file",
				// The query selects image format and size.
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
