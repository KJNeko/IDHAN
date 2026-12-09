import type {URLClassPolicy} from "../packages/sdk/url-class.js";

export const urlClasses = [
	{
		id: "discord",
		version: 1,
		hosts: ["cdn.discordapp.com", {host: "media.discordapp.net", requestRate: {requests: 1, seconds: 2}}],
		sortQueryParameters: true,
		requestRate: {requests: 1, seconds: 2, shareSubdomains: true},
		// Signed CDN links differ only by these expiry parameters.
		ephemeralQuery: ["ex", "hm"],
		url_patterns: [
			{
				name: "Attachment",
				type: "file",
				keepQuery: true,
				patterns: [
					{pathname: "/attachments/:channel/:attachment/:name"}
				]
			}
		]
	}
] as const satisfies readonly URLClassPolicy[];
