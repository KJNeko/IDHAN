import type {ParameterDefinitions} from "./url-class.js";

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
	readonly id: string;
	readonly method: string;
	readonly parameters: ParameterDefinitions;
	readonly urlOnly?: boolean;
}

export interface DiscoveryInput {
	readonly url: string;
}

export interface DiscoveryResult {
	/** The host associates this origin with the discovered URL class. */
	readonly origin: string;
}

export interface DiscoveryMetadata {
	readonly urlClass: string;
	readonly method: string;
}

/** Credentials must match the exact configured hostname. */
export interface OAuthMetadata {
	readonly tokenUrl: string;
	readonly credentialsHost: string;
	readonly defaultClientId?: string;
	readonly defaultClientSecret?: string;
	/** Public plain text. */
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

export interface ParserMetadata {
	readonly formatVersion: 1;
	readonly sdkVersion: string;
	readonly id: string;
	readonly version: number;
	readonly options: readonly OptionMetadata[];
	readonly handlers: readonly GeneratorMetadata[];
	readonly discoveries: readonly DiscoveryMetadata[];
	readonly cookies?: readonly {
		readonly name: string;
		readonly value: string
	}[];
	readonly sensitiveQuery?: readonly string[];
	/** When enabled, the server supplies access_token before dispatch. */
	readonly oauth?: OAuthMetadata;
}

export interface GeneratorInput<Params> {
	/** Origin including scheme and port. */
	domain: string;
	params: Params;
	/** Absent for direct generator calls. */
	url?: string;
}
