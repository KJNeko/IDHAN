import type {Annotation} from "./annotations.js";
import type {UrlState} from "./url-state.js";

export interface ImportOutcome {
	readonly existing: boolean;
}

export interface ImportStatus {
	readonly state: "completed" | "failed" | "skipped" | "canceled";
	readonly succeeded: boolean;
	readonly error?: string;
}

export interface QueuedImport {
	status(): Promise<ImportStatus>;
}

export type MetadataValue = string | number | boolean | null
	| readonly MetadataValue[] | {
	readonly [name: string]: MetadataValue
};

export interface SubscriptionRecommendation {
	generator: string;
	params: Readonly<Record<string, string | number>>;
	label?: string;
}

export interface FileImport {
	postedAt?: number | undefined;
	filename: string;
	postUrl?: URL;
	urls?: readonly URL[];
	tags: Readonly<Record<string, readonly string[]>>;
	annotations?: readonly Annotation[];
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
	url: URL;
	referer?: URL;
	headers?: Readonly<Record<string, string>>;
}

export interface ParserKeyValueStore {
	get<T extends MetadataValue = MetadataValue>(key: string): T | undefined;
	set(key: string, value: MetadataValue, lifetimeSeconds?: number): void;
	delete(key: string): boolean;
}

export interface DomainContext {
	readonly kv: ParserKeyValueStore;
	readonly domain: string;
	readonly options: Readonly<Record<string, unknown>>;
	readonly secrets: Readonly<Record<string, MetadataValue>>;

	setCookie(name: string, value: string): Promise<void>;

	setBasicAuth(username: string, password: string): Promise<void>;
}

export interface DeadSubscriptionSignal {
	readonly reason: string;
}

export interface UnavailableSignal {
	readonly reason: string;
}

export type Checkpoint = { [key: string]: CheckpointValue };
type CheckpointValue = string | number | boolean | null | CheckpointValue[] | Checkpoint;

export interface Session extends DomainContext {
	readonly subscription?: {
		/** Snapshot at the start of this invocation. */
		readonly checkpoint: Readonly<Checkpoint>;
		setCheckpoint(value: Checkpoint): Promise<void>;

		readonly last_run: number | null;
		dead(reason: string): DeadSubscriptionSignal;
	};

	unavailable(reason: string): UnavailableSignal;

	seenUrl(url: URL): Promise<boolean>;

	urlInfo(url: URL): Promise<UrlState>;

	delay(milliseconds: number): Promise<void>;

	queueFollow(options: URL | {
		url: URL;
		tags?: Readonly<Record<string, readonly string[]>>
	}): Promise<void>;

	downloadFile(url: URL, referer?: URL): Promise<ImportableFile>;

	import(file: Blob | ImportableFile, metadata: FileImport): Promise<ImportOutcome>;

	import(file: URL | (FileRequest & {
		refererRequired?: boolean;
	}), metadata: FileImport): Promise<QueuedImport>;
}
