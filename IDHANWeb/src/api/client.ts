import type {
	AutocompleteOptions,
	AutocompleteResult,
	ClearedRelationship,
	DatabaseStats,
	DownloaderGenerator,
	DownloaderOAuthAttempt,
	DownloaderOAuthProvider,
	DownloaderSecretHosts,
	DownloaderSecrets,
	DownloadSessionDetails,
	DownloadSessionStatus,
	DownloadSessionWork,
	FileRelationships,
	JobDispatch,
	JobStatus,
	KeyCheck,
	MetadataRequest,
	MetadataResponse,
	MimeMap,
	SearchRequest,
	SearchResponse,
	SimilarRecords,
	StorageNode,
	SubscriptionCreate,
	SubscriptionGroup,
	SubscriptionGroupCreate,
	SubscriptionGroupUpdate,
	SubscriptionRecommendation,
	SubscriptionUpdate,
	TagDomain,
	TagInfo,
	TagRelationships,
	UndecidedDuplicate,
	VerboseTag,
	VersionInfo,
} from './types';

const KEY_HEADER = 'X-API-Key';

/** Non-2xx responses throw this, carrying the status and decoded JSON or plain-text body. */
export class ApiError extends Error {
	constructor(
		readonly status: number,
		message: string,
		readonly body?: unknown,
	) {
		super(message);
		this.name = 'ApiError';
	}
}

/** The credential presented on authenticated requests. Set by the auth layer after login/restore. */
let currentKey: string | null = null;

export function setKey(key: string | null): void {
	currentKey = key;
}

export function getKey(): string | null {
	return currentKey;
}

interface RequestOptions {
	method?: string;
	body?: unknown;
	signal?: AbortSignal;
	/**
	 * Credential to present. Defaults to the stored key; pass a specific key to authenticate a call
	 * before the client's key is committed (login), or `null` to force an unauthenticated request.
	 */
	key?: string | null;
}

async function request<T>(path: string, options: RequestOptions = {}): Promise<T> {
	const headers = new Headers();
	const key = 'key' in options ? options.key : currentKey;
	if (key) headers.set(KEY_HEADER, key);

	let body: string | undefined;
	if (options.body !== undefined) {
		headers.set('Content-Type', 'application/json');
		body = JSON.stringify(options.body);
	}

	const response = await fetch(path, {method: options.method ?? 'GET', headers, body, signal: options.signal});

	if (!response.ok) throw await readApiError(response, `${options.method ?? 'GET'} ${path}`);

	const text = await response.text();
	const parsed: unknown = text ? safeParse(text) : undefined;
	return parsed as T;
}

/** Also used by panels making requests through the authenticated host fetch API. Consumes the response body. */
export async function readApiError(response: Response, request: string): Promise<ApiError> {
	const text = await response.text();
	const parsed: unknown = text ? safeParse(text) : undefined;
	return new ApiError(response.status, errorMessage(parsed) ?? `${request} → ${response.status}`, parsed);
}

function errorMessage(parsed: unknown): string | null {
	if (typeof parsed === 'string') return parsed.trim() || null;
	if (typeof parsed !== 'object' || parsed === null) return null;
	const detail = (parsed as { error?: unknown }).error;
	return typeof detail === 'string' && detail.length > 0 ? detail : null;
}

function safeParse(text: string): unknown {
	try {
		return JSON.parse(text);
	} catch {
		return text;
	}
}

export const api = {
	/** Unauthenticated; also serves as a plain reachability probe for the server. */
	version(signal?: AbortSignal): Promise<VersionInfo> {
		return request<VersionInfo>('/version', {key: null, signal});
	},

	auth: {
		verifyKey(key: string | null, signal?: AbortSignal): Promise<KeyCheck> {
			return request<KeyCheck>('/auth/verify', {key, signal});
		},
	},

	downloader: {
		oauthProviders(signal?: AbortSignal): Promise<DownloaderOAuthProvider[]> {
			return request('/downloader/oauth/providers', {signal});
		},
		startOAuth(parser: string): Promise<DownloaderOAuthAttempt> {
			return request('/downloader/oauth/start', {method: 'POST', body: {parser}});
		},
		completeOAuth(id: string, callback_url: string): Promise<{ hostname: string }> {
			return request('/downloader/oauth/complete', {method: 'POST', body: {id, callback_url}});
		},
		secrets(signal?: AbortSignal): Promise<DownloaderSecretHosts> {
			return request<DownloaderSecretHosts>('/downloader/secrets', {signal});
		},
		setSecrets(secrets: DownloaderSecrets, signal?: AbortSignal): Promise<{ updated: boolean }> {
			return request('/downloader/secrets', {method: 'POST', body: secrets, signal});
		},
		generators(signal?: AbortSignal): Promise<DownloaderGenerator[]> {
			return request<DownloaderGenerator[]>('/downloader/generators', {signal});
		},
	},

	downloadSessions: {
		list(showSubscriptions: boolean, signal?: AbortSignal): Promise<DownloadSessionStatus[]> {
			return request<DownloadSessionStatus[]>(`/downloader/sessions?show_subs=${showSubscriptions}`, {signal});
		},
		get(sessionId: number, signal?: AbortSignal): Promise<DownloadSessionDetails> {
			return request<DownloadSessionDetails>(`/downloader/session/${sessionId}`, {signal});
		},
		create(name: string | undefined, signal?: AbortSignal): Promise<{ id: number }> {
			return request('/downloader/sessions/create', {method: 'POST', body: name ? {name} : {}, signal});
		},
		add(sessionId: number, work: DownloadSessionWork, signal?: AbortSignal): Promise<void> {
			return request(`/downloader/session/${sessionId}/add`, {method: 'POST', body: work, signal});
		},
		rename(sessionId: number, name: string, signal?: AbortSignal): Promise<void> {
			return request(`/downloader/session/${sessionId}/rename`, {method: 'POST', body: {name}, signal});
		},
		/** Rejects with 409 while the session has running work. */
		remove(sessionId: number, signal?: AbortSignal): Promise<void> {
			return request(`/downloader/session/${sessionId}/delete`, {method: 'DELETE', signal});
		},
		/** Rejects with 409 while the item is running. */
		retry(sessionId: number, itemId: number, signal?: AbortSignal): Promise<void> {
			return request(`/downloader/session/${sessionId}/urls/${itemId}/retry`, {method: 'POST', signal});
		},
		retryFailed(sessionId: number): Promise<{ queued: number }> {
			return request(`/downloader/session/${sessionId}/retry-failed`, {method: 'POST'});
		},
	},

	subscriptions: {
		list(signal?: AbortSignal): Promise<SubscriptionGroup[]> {
			return request<SubscriptionGroup[]>('/subscriptions', {signal});
		},
		createGroup(body: SubscriptionGroupCreate, signal?: AbortSignal): Promise<{ id: number }> {
			return request('/subscriptions/groups/create', {method: 'POST', body, signal});
		},
		updateGroup(groupId: number, body: SubscriptionGroupUpdate, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/groups/${groupId}/update`, {method: 'POST', body, signal});
		},
		removeGroup(groupId: number, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/groups/${groupId}/delete`, {method: 'DELETE', signal});
		},
		add(groupId: number, body: SubscriptionCreate, signal?: AbortSignal): Promise<{ id: number }> {
			return request(`/subscriptions/groups/${groupId}/add`, {method: 'POST', body, signal});
		},
		update(subscriptionId: number, body: SubscriptionUpdate, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/${subscriptionId}/update`, {method: 'POST', body, signal});
		},
		remove(subscriptionId: number, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/${subscriptionId}/delete`, {method: 'DELETE', signal});
		},
		/** Rejects with 409 while the subscription is running. */
		run(subscriptionId: number, forceSync: boolean, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/${subscriptionId}/run?force_sync=${forceSync}`, {method: 'POST', signal});
		},
		/** Most recommending records first; recommendations an existing subscription covers are left out. */
		recommendations(includeDisabled: boolean, signal?: AbortSignal): Promise<SubscriptionRecommendation[]> {
			return request<SubscriptionRecommendation[]>(
				`/subscriptions/recommendations?include_disabled=${includeDisabled}&limit=1000`, {signal});
		},
		updateRecommendation(recommendationId: number, disabled: boolean, signal?: AbortSignal): Promise<void> {
			return request(`/subscriptions/recommendations/${recommendationId}/update`,
				{method: 'POST', body: {disabled}, signal});
		},
	},

	search(body: SearchRequest, signal?: AbortSignal): Promise<SearchResponse> {
		return request<SearchResponse>('/search', {method: 'POST', body, signal});
	},

	recordsMetadata(body: MetadataRequest, signal?: AbortSignal): Promise<MetadataResponse> {
		return request<MetadataResponse>('/records/metadata', {method: 'POST', body, signal});
	},

	deleteRecordFile(recordId: number, signal?: AbortSignal): Promise<{ deleted: boolean }> {
		return request<{ deleted: boolean }>(`/records/${recordId}/file`, {method: 'DELETE', signal});
	},

	/**
	 * Dispatches a metadata reparse over `recordIds`, or over every record when none are given
	 * (POST /jobs/metadata/rescan). Returns as soon as the job is queued.
	 */
	rescanMetadata(recordIds?: readonly number[], signal?: AbortSignal): Promise<JobDispatch> {
		return request<JobDispatch>('/jobs/metadata/rescan', {
			method: 'POST',
			body: recordIds ? {records: [...recordIds]} : {},
			signal,
		});
	},

	deduplicateUrls(signal?: AbortSignal): Promise<JobDispatch> {
		return request<JobDispatch>('/jobs/urls/deduplicate', {method: 'POST', signal});
	},

	recordRelationships(recordId: number, signal?: AbortSignal): Promise<FileRelationships> {
		return request<FileRelationships>(`/relationships/${recordId}`, {signal});
	},

	/** Makes `betterId` king of the duplicate group containing both records. */
	setBetterDuplicate(worseId: number, betterId: number, signal?: AbortSignal): Promise<void> {
		return request<void>('/relationships/duplicates/add', {
			method: 'POST',
			body: {worse_id: worseId, better_id: betterId},
			signal,
		});
	},

	/** Pairs every listed record with every other as alternatives. */
	addAlternatives(recordIds: readonly number[], signal?: AbortSignal): Promise<void> {
		return request<void>('/relationships/alternatives/add', {method: 'POST', body: [...recordIds], signal});
	},

	/** Marks two records as coincidental lookalikes (POST /relationships/unrelated/add). */
	setUnrelated(recordIdA: number, recordIdB: number, signal?: AbortSignal): Promise<void> {
		return request<void>('/relationships/unrelated/add', {
			method: 'POST',
			body: {record_id_a: recordIdA, record_id_b: recordIdB},
			signal,
		});
	},

	/**
	 * Drops whichever direct pair the two records hold: duplicate, alternative or unrelated
	 * (POST /relationships/clear).
	 */
	clearRelationship(recordIdA: number, recordIdB: number, signal?: AbortSignal): Promise<ClearedRelationship> {
		return request<ClearedRelationship>('/relationships/clear', {
			method: 'POST',
			body: {record_id_a: recordIdA, record_id_b: recordIdB},
			signal,
		});
	},

	/**
	 * Return undecided pairs ordered by record ID, then distance. `limit` controls lookahead
	 * size.
	 */
	nextUndecidedDuplicate(
		opts: { distance?: number; limit?: number } = {},
		signal?: AbortSignal,
	): Promise<UndecidedDuplicate> {
		const params = new URLSearchParams();
		if (opts.distance !== undefined) params.set('distance', String(opts.distance));
		if (opts.limit !== undefined) params.set('limit', String(opts.limit));
		const query = params.toString();
		return request<UndecidedDuplicate>(`/relationships/duplicates/undecided${query ? `?${query}` : ''}`, {signal});
	},

	/** Records whose perceptual hash is within `distance` differing bits of one record's. */
	recordsSimilar(
		recordId: number,
		opts: { distance?: number; limit?: number; includeUnrelated?: boolean; includeRelated?: boolean } = {},
		signal?: AbortSignal,
	): Promise<SimilarRecords> {
		const params = new URLSearchParams();
		if (opts.distance !== undefined) params.set('distance', String(opts.distance));
		if (opts.limit !== undefined) params.set('limit', String(opts.limit));
		if (opts.includeUnrelated !== undefined) params.set('include_unrelated', String(opts.includeUnrelated));
		if (opts.includeRelated !== undefined) params.set('include_related', String(opts.includeRelated));
		const query = params.toString();
		return request<SimilarRecords>(`/relationships/${recordId}/similar${query ? `?${query}` : ''}`, {signal});
	},

	async autocompleteTags(
		prefix: string,
		opts: AutocompleteOptions = {},
		signal?: AbortSignal,
	): Promise<AutocompleteResult[]> {
		const params = new URLSearchParams({tag: prefix});
		const domains = opts.domains ?? (opts.domain !== undefined ? [opts.domain] : []);
		for (const domain of domains) params.append('tag_domains', String(domain));
		params.set('tag_display_type', opts.display ?? 'display');
		params.set('include_unused', String(opts.includeUnused ?? true));
		if (opts.limit !== undefined) params.set('limit', String(opts.limit));
		const raw = await request<AutocompleteRow[]>(`/tags/autocomplete?${params.toString()}`, {signal});
		return raw.map((row) => ({
			tag_id: row.tag_id,
			text: row.tag_text ?? row.value ?? '',
			count: row.count,
			similarity: row.similarity,
		}));
	},

	listMimes(signal?: AbortSignal): Promise<MimeMap> {
		return request<MimeMap>('/mime', {signal});
	},
};

interface AutocompleteRow {
	tag_id: number;
	tag_text?: string;
	value?: string;
	count?: number;
	similarity?: number;
}

export const tags = {
	listDomains(signal?: AbortSignal): Promise<TagDomain[]> {
		return request<TagDomain[]>('/tags/domain/list', {signal});
	},

	info(tagId: number, options: { domains?: readonly number[]; signal?: AbortSignal } = {}): Promise<TagInfo> {
		const params = new URLSearchParams();
		for (const domain of options.domains ?? []) params.append('tag_domains', String(domain));
		const query = params.toString();
		return request<TagInfo>(`/tags/${tagId}/info${query ? `?${query}` : ''}`, {signal: options.signal});
	},

	relationships(tagDomainId: number, tagId: number, signal?: AbortSignal): Promise<TagRelationships> {
		return request<TagRelationships>(`/tags/${tagDomainId}/${tagId}/relationships`, {signal});
	},

	activeVerbose(recordId: number, signal?: AbortSignal): Promise<VerboseTag[]> {
		return request<VerboseTag[]>(`/records/${recordId}/tags/active/verbose`, {signal});
	},

	/**
	 * Add tags (text "namespace:subtag", a bare subtag, or an existing tag id) to every record in the
	 * list, in one domain. Unknown text tags are created server-side.
	 */
	addToRecords(recordIds: number[], tagsToAdd: Array<string | number>, tagDomainId: number, signal?: AbortSignal): Promise<void> {
		return request<void>(`/records/tags/add?tag_domain_id=${tagDomainId}`, {
			method: 'POST',
			body: {records: recordIds, tags: tagsToAdd},
			signal,
		});
	},

	/**
	 * Remove tag ids from records. The remove endpoint is per-record (a "set" per record), so the same
	 * ids are removed from each. Removal is by id only, so resolve text to an id first.
	 */
	removeFromRecords(recordIds: number[], tagIds: number[], tagDomainId: number, signal?: AbortSignal): Promise<void> {
		return request<void>(`/records/tags/remove?tag_domain_id=${tagDomainId}`, {
			method: 'POST',
			body: {records: recordIds, sets: recordIds.map(() => tagIds)},
			signal,
		});
	},
};

export const stats = {
	database(signal?: AbortSignal): Promise<DatabaseStats> {
		return request<DatabaseStats>('/db/stats', {signal});
	},

	/** Per-table PostgreSQL storage as a tree (table → indexes), sized in bytes. */
	storage(signal?: AbortSignal): Promise<StorageNode> {
		return request<StorageNode>('/db/stats/sunburst', {signal});
	},
};

/** Every frame's `event:` names its stream; the payload's `type` field names the event within it. */
export const EVENT_STREAMS = {
	downloader: 'downloader',
	item: 'item',
	job: 'job',
	subscription: 'subscription',
} as const;

export type EventStream = typeof EVENT_STREAMS[keyof typeof EVENT_STREAMS];

type StreamPayload = Record<string, unknown>;

type StreamHandlers = {
	onEvent: (stream: string, payload: StreamPayload) => void;
	onError?: (message: string) => void;
	onOpen?: () => void;
};

type EventSubscription = {
	streams: readonly EventStream[] | null;
	handlers: StreamHandlers;
};

type SharedStream = {
	subscriptions: Set<EventSubscription>;
	close: () => void;
	path: string | null;
};

let sharedStream: SharedStream | null = null;

function streamPath(subscriptions: Set<EventSubscription>): string | null {
	if (subscriptions.size === 0) return null;
	const streams = new Set<string>();
	for (const subscription of subscriptions) {
		if (subscription.streams === null || subscription.streams.length === 0) return '/events';
		for (const stream of subscription.streams) streams.add(stream);
	}
	return `/events?filter=${encodeURIComponent([...streams].sort().join(','))}`;
}

function matchesSubscription(subscription: EventSubscription, stream: string): boolean {
	return !subscription.streams?.length || subscription.streams.includes(stream as EventStream);
}

function startSharedStream(stream: SharedStream): void {
	const path = streamPath(stream.subscriptions);
	if (path === stream.path) return;

	stream.close();
	stream.path = path;
	if (path === null) return;

	stream.close = watchSSE(path, {
		onOpen: () => {
			for (const subscription of [...stream.subscriptions]) subscription.handlers.onOpen?.();
		},
		onError: (message) => {
			for (const subscription of [...stream.subscriptions]) subscription.handlers.onError?.(message);
		},
		onEvent: (name, data) => {
			const parsed = safeParse(data);
			if (typeof parsed !== 'object' || parsed === null) return;
			const payload = parsed as StreamPayload;
			for (const subscription of [...stream.subscriptions]) {
				if (matchesSubscription(subscription, name)) subscription.handlers.onEvent(name, payload);
			}
		},
	});
}

/** One shared connection; adding or removing subscribers reconnects once with the union of their filters. */
function sharedWatchSSE(
	streams: readonly EventStream[] | null,
	handlers: StreamHandlers,
): () => void {
	if (sharedStream === null) {
		sharedStream = {
			subscriptions: new Set(), close: () => {
			}, path: null,
		};
	}
	const stream = sharedStream;
	const subscription = {streams, handlers};
	stream.subscriptions.add(subscription);
	startSharedStream(stream);

	return () => {
		stream.subscriptions.delete(subscription);
		startSharedStream(stream);
		if (stream.subscriptions.size === 0 && sharedStream === stream) sharedStream = null;
	};
}

/** Raw events from the selected streams. Nothing is replayed. */
export function watchEvents(
	handlers: {
		onEvent: (event: { stream: string; type: string; payload: StreamPayload }) => void;
		onError?: (message: string) => void;
		onOpen?: () => void;
	},
	streams?: readonly EventStream[],
): () => void {
	const selected = streams?.length ? [...new Set(streams)].sort() : [];
	return sharedWatchSSE(selected.length ? selected : null, {
		onOpen: handlers.onOpen,
		onError: handlers.onError,
		onEvent: (stream, payload) => handlers.onEvent({
			stream, type: typeof payload.type === 'string' ? payload.type : '', payload,
		}),
	});
}

function watchSSE(path: string, handlers: {
	onEvent: (name: string, data: string) => void;
	onError?: (message: string) => void;
	onOpen?: () => void
}): () => void {
	let controller: AbortController | null = null;
	let retry: ReturnType<typeof setTimeout> | undefined;
	let closed = false;
	let backoff = 1000;

	const scheduleReconnect = () => {
		if (closed) return;
		retry = setTimeout(connect, backoff);
		backoff = Math.min(backoff * 2, 15000);
	};

	const connect = async () => {
		if (closed) return;

		controller = new AbortController();
		const headers = new Headers({Accept: 'text/event-stream'});
		if (currentKey) headers.set(KEY_HEADER, currentKey);

		try {
			const response = await fetch(path, {headers, signal: controller.signal});
			if (!response.ok || response.body === null) {
				const body = await response.text();
				handlers.onError?.(errorMessage(safeParse(body)) ?? `SSE connection failed: ${response.status}`);
				if (response.status === 401 || response.status === 403) {
					closed = true;
					return;
				}
				scheduleReconnect();
				return;
			}

			backoff = 1000;
			handlers.onOpen?.();

			const reader = response.body.pipeThrough(new TextDecoderStream()).getReader();
			let buffered = '';
			let eventName = 'message';
			let data: string[] = [];

			const dispatch = () => {
				if (data.length > 0) handlers.onEvent(eventName, data.join('\n'));
				eventName = 'message';
				data = [];
			};

			const consumeLine = (line: string) => {
				if (line === '') {
					dispatch();
					return;
				}
				if (line.startsWith(':')) return;

				const separator = line.indexOf(':');
				const field = separator === -1 ? line : line.slice(0, separator);
				const value = separator === -1 ? '' : line.slice(separator + 1).replace(/^ /, '');
				if (field === 'event') eventName = value;
				if (field === 'data') data.push(value);
			};

			while (!closed) {
				const next = await reader.read();
				if (next.done) break;

				buffered += next.value.replace(/\r/g, '');
				let newline = buffered.indexOf('\n');
				while (newline !== -1) {
					consumeLine(buffered.slice(0, newline));
					buffered = buffered.slice(newline + 1);
					newline = buffered.indexOf('\n');
				}
			}
		} catch (error) {
			if (!closed && !(error instanceof DOMException && error.name === 'AbortError')) {
				handlers.onError?.('Lost the event stream; retrying.');
			}
		}

		scheduleReconnect();
	};

	void connect();

	return () => {
		closed = true;
		if (retry !== undefined) clearTimeout(retry);
		controller?.abort();
	};
}

type JobHandlers = {
	onJobs: (jobs: JobStatus[]) => void;
	onError?: (message: string) => void;
};

type JobStream = {
	jobs: Map<number, JobStatus>;
	handlers: Set<JobHandlers>;
	ready: boolean;
	close: () => void;
};

let jobStream: JobStream | null = null;

function isJobStatus(value: unknown): value is JobStatus {
	if (typeof value !== 'object' || value === null) return false;
	const job = value as Partial<JobStatus>;
	return typeof job.job_id === 'number' && typeof job.status === 'string' && typeof job.completed === 'boolean';
}

function applyJobEvent(stream: JobStream, payload: StreamPayload): boolean {
	if (payload.type === 'snapshot') {
		const jobs = payload.jobs;
		if (!Array.isArray(jobs) || !jobs.every(isJobStatus)) return false;
		stream.jobs = new Map(jobs.map(job => [job.job_id, job]));
		return true;
	}
	if (payload.type === 'response' && typeof payload.job_id === 'number') {
		const job = stream.jobs.get(payload.job_id);
		if (!job) return false;
		stream.jobs.set(payload.job_id, {...job, response: payload.response});
		return true;
	}
	if (payload.type !== 'status') return false;
	if (typeof payload.job_id === 'number' && payload.removed === true) {
		stream.jobs.delete(payload.job_id);
		return true;
	}
	if (!isJobStatus(payload)) return false;
	stream.jobs.set(payload.job_id, payload);
	return true;
}

/** One shared connection and current snapshot for every job consumer, including late subscribers. */
export function watchJobs(handlers: JobHandlers): () => void {
	if (!jobStream) {
		const stream: JobStream = {
			jobs: new Map(), handlers: new Set(), ready: false, close: () => {
			}
		};
		jobStream = stream;
		stream.close = sharedWatchSSE([EVENT_STREAMS.job], {
			onOpen: () => {
				stream.ready = true;
				stream.jobs.clear();
				for (const handler of [...stream.handlers]) handler.onJobs([]);
			},
			onError: (message) => {
				for (const handler of [...stream.handlers]) handler.onError?.(message);
			},
			onEvent: (_stream, payload) => {
				if (!applyJobEvent(stream, payload)) return;
				if (!stream.ready) return;
				const jobs = [...stream.jobs.values()].sort((a, b) => a.job_id - b.job_id);
				for (const handler of [...stream.handlers]) handler.onJobs(jobs);
			},
		});
	}
	const stream = jobStream;
	stream.handlers.add(handlers);
	queueMicrotask(() => {
		if (stream.ready && stream.handlers.has(handlers)) handlers.onJobs([...stream.jobs.values()].sort((a, b) => a.job_id - b.job_id));
	});
	return () => {
		stream.handlers.delete(handlers);
		if (stream.handlers.size > 0) return;
		stream.close();
		if (jobStream === stream) jobStream = null;
	};
}

/**
 * URL for an <img> or <video> whose element cannot set request headers. The credential therefore
 * rides in the `idhan_key` query parameter, which the server accepts alongside the header.
 */
export function thumbnailUrl(recordId: number, size = 256): string {
	const edge = Math.max(1, Math.round(size));
	const params = new URLSearchParams({size: String(edge)});
	if (currentKey) params.set('idhan_key', currentKey);
	return `/records/${recordId}/thumbnail?${params.toString()}`;
}

export function fileUrl(recordId: number, opts: { download?: boolean } = {}): string {
	const params = new URLSearchParams();
	if (opts.download) params.set('download', 'true');
	if (currentKey) params.set('idhan_key', currentKey);
	const query = params.toString();
	return `/records/${recordId}/file${query ? `?${query}` : ''}`;
}
