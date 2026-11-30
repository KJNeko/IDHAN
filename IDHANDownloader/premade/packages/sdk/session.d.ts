export interface ImportOutcome {
	readonly existing: boolean;
}

export interface FollowResult {
	readonly status: "completed" | "failed" | "already_explored" | "unsupported";
	readonly imports: readonly (ImportOutcome & { readonly recordId?: number })[];
	readonly error?: string;
}

export interface RequestOptions extends FileRequest {
	responseType: "text";
	/** Return HTTP error responses to the caller, including a discovery probe's expected 404. */
	allowHttpErrors?: boolean;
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
	metadata: Readonly<Record<string, MetadataValue>>;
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

export interface FileStream {
	pipeTo(destination: ImportWritable): Promise<void>;
}

/** In-memory JSON cache shared by this parser across site origins, sessions and instances. */
export interface ParserKeyValueStore {
	/** Returns undefined for a missing/expired key. A hit restarts its stored lifetime. */
	get<T extends MetadataValue = MetadataValue>(key: string): T | undefined;

	/** Stores a JSON copy. Lifetime is in whole seconds and defaults to one day. */
	set(key: string, value: MetadataValue, lifetimeSeconds?: number): void;

	delete(key: string): boolean;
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

/** Bound to one URL invocation, including after awaits. */
export interface Session extends DomainContext {
	request(options: RequestOptions): Promise<TextResponse>;

	/** Uses this invocation's host even when called by a retained parser method. */
	fetch(input: RequestInfo | URL, init?: RequestInit): Promise<Response>;

	delay(milliseconds: number): Promise<void>;

	queueFollow(input: string | {
		url: string;
		tags?: Readonly<Record<string, readonly string[]>>
	}): PromiseLike<FollowResult>;

	/** Resolves once the source URL has been accepted for processing. */
	follow(options: {
		url: string;
		/** Added to descendant imports alongside the destination parser's tags. */
		tags?: Readonly<Record<string, readonly string[]>>
	}): Promise<void>;

	downloadFile(url: string, referer?: string): Promise<ImportableFile>;

	import(file: Blob | ImportableFile, metadata: FileImport): Promise<ImportOutcome>;
}
