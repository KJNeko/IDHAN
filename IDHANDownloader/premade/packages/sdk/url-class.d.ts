export interface URLClassPatternDefinition extends Readonly<URLPatternInit> {
	/** Required query keys, with literal values or whole-value captures such as ':tags'. */
	readonly query?: Readonly<Record<string, string>>;
	/** Query keys preserved when present in a stored URL. They do not affect matching. */
	readonly optionalQueryParameters?: readonly string[];
}

/** What a matched URL is. "file" is reserved for URLs that directly produce a file. */
export type URLType = "file" | "post" | "gallery";

export interface ParameterDefinition {
	readonly name: string;
	readonly type: "string" | "integer";
	readonly optional?: boolean;
	readonly pattern?: string;
	readonly default?: string | number;
	readonly minimum?: number;
	readonly maximum?: number;
}


export type ParameterDefinitions = Readonly<Record<string, ParameterDefinition>>;

/** Preserves required and optional parameters while deriving their value types. */
export type ParameterValues<Definitions extends ParameterDefinitions> = {
	[Name in keyof Definitions as Definitions[ Name ] extends {
		readonly optional: true
	} ? never : Name]: Definitions[Name]["type"] extends "integer" ? number : string;
} & {
	[Name in keyof Definitions as Definitions[ Name ] extends {
		readonly optional: true
	} ? Name : never]?: Definitions[Name]["type"] extends "integer" ? number : string;
};

export type RequestRateDefinition = {
	/** Space request starts evenly across the window instead of allowing a burst. Defaults to false. */
	readonly spread?: boolean;
	/** Maximum occupied transfers in this lane. Defaults to 1. */
	readonly concurrency?: number;
	readonly requests: number;
	readonly seconds: number;
	readonly shareSubdomains?: boolean;
} | {
	readonly concurrency: number;
	readonly shareSubdomains?: boolean;
	readonly spread?: never;
	readonly requests?: never;
	readonly seconds?: never;
};

export type HostDefinition = string | {
	/** A leading '*.' applies this host's lane settings to its subdomains too. */
	readonly host: string;
	readonly requestRate?: RequestRateDefinition | false;
	/** Replaces the class's userAgent for this host. */
	readonly userAgent?: string;
	readonly retry?: readonly {
		readonly code: number;
		readonly count: number;
		/** Seconds the whole lane pauses before each retry, for hosts that hide rate limits behind this status. */
		readonly wait?: number;
	}[];
	/**
	 * Host that stored and compared URLs on exactly this host use instead, e.g. "img4.gelbooru.com"
	 * on "img2.gelbooru.com". Only the host changes, and requests still go to the original URL.
	 * Not allowed on '*.' hosts.
	 */
	readonly pointsTo?: string;
};

/** Routing and lane settings for a site. A class without a parser only applies this policy. */
export interface URLClassPolicy {
	readonly id: string;
	readonly version: number;
	readonly hosts: readonly HostDefinition[];
	/** Recognized page URLs; without a matching parser these must not be inspected as files. */
	readonly url_patterns?: readonly {
		readonly name: string;
		/** Stored as the URL's type, replacing any earlier one. Omit to leave the type unknown. */
		readonly type?: URLType;
		readonly patterns: readonly URLClassPatternDefinition[];
		/** Query parameters deleted from URLs matching these patterns, e.g. "tags" on a booru post link. */
		readonly removeQuery?: readonly string[];
		/** Keeps query parameters the patterns do not declare, e.g. "format" on a media URL. Defaults to false. */
		readonly keepQuery?: boolean;
	}[];
	/** Sorts query parameters by name when URLs are normalized. Defaults to true. */
	readonly sortQueryParameters?: boolean;
	/** Set to false to omit the fragment from canonical URLs. Defaults to true. */
	readonly compareFragment?: boolean;
	/** Classes without a request rate are limited to one request every five seconds. */
	readonly requestRate?: RequestRateDefinition | false;
	/**
	 * User-Agent sent to this class's hosts when a request sets none. A per-host override stored
	 * on the server replaces both this and any request header.
	 */
	readonly userAgent?: string;
	readonly removeQuery?: readonly string[];
	/**
	 * Query parameters kept for requests but stripped from stored and compared URLs, such as signed
	 * expiry tokens. Normalization keeps them aside, separately from the URL.
	 */
	readonly ephemeralQuery?: readonly string[];
}

export interface URLClassDefinition extends URLClassPolicy {
	readonly parser: string;
	readonly url_patterns: readonly {
		readonly name: string;
		/** Omit to recognize and canonicalize the URL without running a generator. */
		readonly generator?: string;
		/** Stored as the URL's type, replacing any earlier one. Omit to leave the type unknown. */
		readonly type?: URLType;
		readonly patterns: readonly URLClassPatternDefinition[];
		/** Query parameters deleted from URLs matching these patterns, e.g. "tags" on a booru post link. */
		readonly removeQuery?: readonly string[];
		/** Keeps query parameters the patterns do not declare, e.g. "format" on a media URL. Defaults to false. */
		readonly keepQuery?: boolean;
	}[];
}

/** Restricts each URL pattern's generator to an ID declared with @generator. */
export type BoundURLClass<Parameters extends Record<string, ParameterDefinitions>> =
	Omit<URLClassDefinition, "url_patterns"> & {
	readonly url_patterns: readonly (URLClassDefinition["url_patterns"][number] & {
		readonly generator?: keyof Parameters & string
	})[];
};
