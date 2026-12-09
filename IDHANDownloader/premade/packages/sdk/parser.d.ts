import type {ParameterDefinitions} from "./url-class.js";

/** Declared by the author; the decorated accessor must have the matching type and initializer. */
export type OptionDefinition =
	{
		readonly description: string
	}
	& (
	{
		readonly type: "boolean";
		readonly default: boolean
	}
	| {
	readonly type: "number";
	readonly default: number;
	readonly minimum?: number;
	readonly integer?: boolean
}
	| {
	readonly type: "string";
	readonly default: string
}
	| {
	readonly type: "string[]";
	readonly default: readonly string[]
}
	);

export type OptionMetadata = OptionDefinition & {
	readonly name: string
};

export interface GeneratorMetadata {
	/** Stable operation ID referenced by URL classes. */
	readonly id: string;
	readonly method: string;
	readonly parameters: ParameterDefinitions;
	readonly urlOnly?: boolean;
}

export interface DiscoveryInput {
	/** Original absolute URL that no ordinary URL-class pattern accepted. */
	readonly url: string;
}

export interface DiscoveryResult {
	/** Origin to associate with the hook's URL class before retrying the original URL. */
	readonly origin: string;
}

export interface DiscoveryMetadata {
	readonly urlClass: string;
	readonly method: string;
}

/** Server-managed refresh-token exchange. Credentials are read from the exact configured hostname. */
export interface OAuthMetadata {
	readonly tokenUrl: string;
	readonly credentialsHost: string;
	readonly defaultClientId?: string;
	readonly defaultClientSecret?: string;
	/** Public, plain-text instructions for configuring this provider's credentials. */
	readonly setupInstructions?: string;
	readonly headers?: Readonly<Record<string, string>>;
	readonly tokenParameters?: Readonly<Record<string, string>>;
	readonly responseKey?: string;
	readonly authorization?: {
		readonly url: string;
		readonly redirectUri: string;
		readonly parameters?: Readonly<Record<string, string>>;
		readonly exchangeParameters?: Readonly<Record<string, string>>;
		readonly exchangeHeaders?: Readonly<Record<string, string>>;
		readonly sendState?: boolean;
		readonly sendRedirectUri?: boolean;
		readonly sendClientId?: boolean;
	};
	readonly md5Timestamp?: {
		readonly timeHeader: string;
		readonly hashHeader: string;
		readonly salt: string;
	};
}

/**
 * @parser publishes this object as the default-exported class's static `metadata` property.
 * QuickJS reads module.default.metadata and JSON-serializes that object for IDHAN.
 * Discovery requires module evaluation but never constructs a parser or a Session.
 */
export interface ParserMetadata {
	readonly formatVersion: 1;
	readonly sdkVersion: string;
	readonly id: string;
	readonly version: number;
	readonly options: readonly OptionMetadata[];
	readonly handlers: readonly GeneratorMetadata[];
	/** Invoked for unrecognized URLs before automatic file inspection, not as generators. */
	readonly discoveries: readonly DiscoveryMetadata[];
	/** These cookies apply to the session's current host. */
	readonly cookies?: readonly {
		readonly name: string;
		readonly value: string
	}[];
	readonly sensitiveQuery?: readonly string[];
	/** With <parser id>.oauth enabled, the server supplies access_token before starting work. */
	readonly oauth?: OAuthMetadata;
}

export interface GeneratorInput<Params> {
	/** Absolute origin, including scheme and any non-default port. */
	domain: string;
	params: Params;
	/** Absent for a direct generator invocation from a client UI. */
	url?: string;
}
