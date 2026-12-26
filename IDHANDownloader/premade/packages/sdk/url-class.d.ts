export interface URLClassPatternDefinition extends Readonly<URLPatternInit> {
	/** Required literals or whole-value captures such as ":tags". */
	readonly query?: Readonly<Record<string, string>>;
	/** Preserved in stored URLs without affecting matching. */
	readonly optionalQueryParameters?: readonly string[];
}

export type URLType = "file" | "post" | "gallery";

export type ParameterDefinition = {
	readonly name: string;
	readonly optional?: boolean;
} & ({
	readonly type: "string";
	readonly pattern?: string;
	readonly default?: string;
} | {
	readonly type: "integer";
	readonly default?: number;
	readonly minimum?: number;
	readonly maximum?: number;
});

export type ParameterDefinitions = Readonly<Record<string, ParameterDefinition>>;

export type RequestRateDefinition = {
	/** Space requests evenly to prevent bursts. */
	readonly spread?: boolean;
	/** Defaults to one transfer. */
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
	/** Prefix with "*." to include subdomains. */
	readonly host: string;
	readonly requestRate?: RequestRateDefinition | false;
	readonly userAgent?: string;
	readonly retry?: readonly {
		readonly code: number;
		readonly count: number;
		/** Seconds to pause the entire lane before retrying. */
		readonly wait?: number;
	}[];
	/** Canonical host for storage and comparison only. Requires an exact host match. */
	readonly pointsTo?: string;
};

interface URLRoute {
	readonly name: string;
	readonly type?: URLType;
	readonly patterns: readonly URLClassPatternDefinition[];
	readonly removeQuery?: readonly string[];
	/** Preserve undeclared query parameters. */
	readonly keepQuery?: boolean;
}

export interface URLClassPolicy {
	readonly id: string;
	readonly version: number;
	readonly hosts: readonly HostDefinition[];
	/** Recognized pages bypass automatic file inspection. */
	readonly url_patterns?: readonly URLRoute[];
	/** Defaults to true. */
	readonly sortQueryParameters?: boolean;
	/** Defaults to true. */
	readonly compareFragment?: boolean;
	/** Defaults to one request every five seconds. */
	readonly requestRate?: RequestRateDefinition | false;
	/** Server overrides take precedence over request headers. */
	readonly userAgent?: string;
	readonly removeQuery?: readonly string[];
	/** Send these parameters but omit them from stored URLs. */
	readonly ephemeralQuery?: readonly string[];
}

export interface URLClassDefinition extends URLClassPolicy {
	readonly parser: string;
	readonly url_patterns: readonly (URLRoute & {
		/** Omit to canonicalize without running a generator. */
		readonly generator?: string;
	})[];
}

export type BoundURLClass<GeneratorId extends string> =
	Omit<URLClassDefinition, "url_patterns"> & {
	readonly url_patterns: readonly (URLRoute & {
		readonly generator?: GeneratorId;
	})[];
};
