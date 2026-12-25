import type {Annotation} from "./annotations.js";
import type {UrlState} from "./url-state.js";

export interface ImportOutcome {
	readonly existing: boolean;
}

export interface ImportStatus {
	readonly state: "completed" | "failed" | "skipped" | "canceled";
	/** True only for "completed". */
	readonly succeeded: boolean;
	readonly error?: string;
}

/** A URL import the host has accepted; it downloads and imports independently of the parser. */
export interface QueuedImport {
	/** Resolves once the import has finished, whatever the outcome. */
	status(): Promise<ImportStatus>;
}

export interface RequestOptions extends FileRequest {
	responseType: "text";
	/** Return HTTP error responses to the caller, including a discovery probe's expected 404. */
	allowHttpErrors?: boolean;
	/** Prefer the supplied User-Agent for APIs that require a specific client identity. */
	preserveUserAgent?: boolean;
}

export type MetadataValue = string | number | boolean | null
	| readonly MetadataValue[] | {
	readonly [name: string]: MetadataValue
};

export interface TextResponse {
	url: string;
	status: number;
	headers: Readonly<Record<string, string>>;
	body: string;
}

/** A subscription to suggest for this file's creator, e.g. {generator: "search", params: {tags: "artist_name"}}. */
export interface SubscriptionRecommendation {
	/** A generator of this parser. */
	generator: string;
	/** Matches a subscription whose parameters include every entry, so a parameter with a default can be left out. */
	params: Readonly<Record<string, string | number>>;
	/** Shown in place of the parameters, e.g. a creator name for a numeric user ID. */
	label?: string;
}

export interface FileImport {
	/** Source post publication time as integer Unix seconds; omit when the site supplies no date. */
	postedAt?: number | undefined;
	filename: string;
	urls: readonly {
		url: string;
		type: "post" | "file"
	}[];
	discoveredUrls: readonly string[];
	tags: Readonly<Record<string, readonly string[]>>;
	/** Replaces the file's annotations from this post; an empty list clears them. Omit to leave them unchanged. */
	annotations?: readonly Annotation[];
	metadata: Readonly<Record<string, MetadataValue>>;
	/** Recorded only when the file is imported outside a subscription's own session. */
	recommendedSubscriptions?: readonly SubscriptionRecommendation[];
}

export interface ImportWritable {
	write(chunk: Uint8Array): Promise<void>;
	abort(): Promise<void>;
}

export interface ImportableFile {
	readonly writable: ImportWritable | null;
}

export interface FileRequest {
	url: string;
	referer?: string;
	headers?: Readonly<Record<string, string>>;
}

/** In-memory JSON cache shared by this parser across site origins, sessions and instances. */
export interface ParserKeyValueStore {
	/** Returns undefined for a missing/expired key. A hit restarts its stored lifetime. */
	get<T extends MetadataValue = MetadataValue>(key: string): T | undefined;

	/** Stores a JSON copy. Lifetime is in whole seconds and defaults to one day. */
	set(key: string, value: MetadataValue, lifetimeSeconds?: number): void;

	delete(key: string): boolean;
}

/** JSON values stored in the database for one subscription; they persist across runs and server restarts. */
export interface SubscriptionKeyValueStore {
	/** Resolves undefined for a missing/expired key. A hit restarts a stored lifetime. */
	get<T extends MetadataValue = MetadataValue>(key: string): Promise<T | undefined>;

	/** Stores a JSON copy. Without a lifetime (whole seconds) the entry never expires. */
	set(key: string, value: MetadataValue, lifetimeSeconds?: number): Promise<void>;

	delete(key: string): Promise<boolean>;
}

export interface DomainContext {
	readonly kv: ParserKeyValueStore;
	/** Configured site origin. Its hostname defines the secret scope for this session. */
	readonly domain: string;
	/** Host-provided overrides. applyOptions validates these against the parser's decorators. */
	readonly options: Readonly<Record<string, unknown>>;
	/** The configured domain's JSON object, shared with its subdomains. Empty when absent. */
	readonly secrets: Readonly<Record<string, MetadataValue>>;

	setCookie(name: string, value: string): Promise<void>;

	setBasicAuth(username: string, password: string): Promise<void>;

}

/** Native signal created by session.subscription.dead(). */
export interface DeadSubscriptionSignal {
	readonly reason: string;
}

/** Bound to one URL invocation, including after awaits. */
export interface Session extends DomainContext {
	/** True for a scheduled subscription check after the subscription's first complete sync. */
	readonly isSubscription: boolean;

	/** Present for subscription work, including the first sync. */
	readonly subscription?: {
		/** The previous successful run's start in Unix seconds, or null when there is no prior success. */
		readonly last_run: number | null;
		/** Throw the returned signal from the root generator to stop automatic checks until a manual run.
		 * Example: throw session.subscription.dead("Artist no longer exists");
		 */
		dead(reason: string): DeadSubscriptionSignal;
	};

	/** Present for any work in a subscription's session, including its syncs. Cleared when the subscription's parameters change. */
	readonly subscriptionKv?: SubscriptionKeyValueStore;

	/** True when this session has already queued the URL, in this check or an earlier one. */
	seenUrl(url: string): Promise<boolean>;

	/** What the database knows about the URL, regardless of which session found it. */
	urlInfo(url: string): Promise<UrlState>;

	request(options: RequestOptions): Promise<TextResponse>;

	/** Uses this invocation's host even when called by a retained parser method. */
	fetch(input: RequestInfo | URL, init?: RequestInit): Promise<Response>;

	delay(milliseconds: number): Promise<void>;

	/** Submits the URL to the host and resolves once the host accepts it. */
	queueFollow(options: string | {
		url: string;
		/** Tags supplied to the host with the followed URL. */
		tags?: Readonly<Record<string, readonly string[]>>
	}): Promise<void>;

	downloadFile(url: string, referer?: string): Promise<ImportableFile>;

	import(file: Blob | ImportableFile, metadata: FileImport): Promise<ImportOutcome>;

	/** Resolves when the host accepts the URL for download and import; await status() on the result to wait for the import itself. */
	import(file: string | (FileRequest & {
		/** Record the supplied referer by default. Set false to send it without recording it. */
		refererRequired?: boolean;
	}), metadata: FileImport): Promise<QueuedImport>;
}
