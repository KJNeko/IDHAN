import {JobApi} from './JobApi.js';
import {SubscriptionApi} from './SubscriptionApi.js';
import type {RecordID, TagDomainID, TagID} from './ids.js';
import {checkRecordID} from './internal/integers.js';
import {Http, jsonBody, query} from './Http.js';
import {IDHANRecord, type TagInput} from './Record.js';
import type {RecordBatch} from './RecordInfo.js';
import {metadataBatches} from './internal/recordMetadata.js';
import type {
	AutocompleteOptions, HostBandwidth, ClientOptions, FileImportResult, ImportHistoryOptions, ImportHistoryResponse,
	DirectTagRelationships, NamedRelationshipSet, RelationshipEdit, RelationshipOwner,
	RelationshipSet,
	RelationshipStep,
	SearchOptions,
	SearchResult,
	TagDomain,
	TagInfo,
	TagMatch,
	TagRelationshipPair,
	VersionResponse
} from './types.js';

const importTimeBatchSize = 10000;

/** HTTP-only access to the media library. */
export class IDHANLibrary {
	public readonly host: string;
	public api_key?: string;
	readonly #http = new Http(this);
	public readonly jobApi = new JobApi(this.#http);
	public readonly subscriptionApi = new SubscriptionApi(this.#http);

	constructor(options: ClientOptions) {
		this.host = options.host.replace(/\/+$/, '');
		this.api_key = options.api_key;
	}

	public version(): Promise<VersionResponse> {
		return this.#http.version();
	}

	public verifyAuthentication(): Promise<{ authenticated: boolean }> {
		return this.#http.json('/auth/verify');
	}

	public async retryDownloadItem(sessionId: number, itemId: number): Promise<void> {
		await this.#http.response(`/downloader/session/${sessionId}/urls/${itemId}/retry`, {method: 'POST'});
	}

	public retryFailedDownloads(sessionId: number): Promise<{ queued: number }> {
		return this.#http.json(`/downloader/session/${sessionId}/retry-failed`, {method: 'POST'});
	}

	public async deleteDownloadSession(sessionId: number): Promise<void> {
		await this.#http.response(`/downloader/session/${sessionId}/delete`, {method: 'DELETE'});
	}

	public setDownloadErrorSilenced(sessionId: number, itemId: number, silenced: boolean): Promise<void> {
		return this.#http.update(`/downloader/session/${sessionId}/urls/${itemId}/silence`, {silenced});
	}

	public async thumbnailSizes(signal?: AbortSignal): Promise<number[] | undefined> {
		const {thumbnails} = await this.#http.json<{ thumbnails: { cacheable_sizes?: number[] } }>(
			'/stats/cache', {signal}
		);
		return thumbnails.cacheable_sizes?.filter((size) => size > 0 && size <= 4096).sort((a, b) => a - b);
	}

	public record(id: RecordID): IDHANRecord {
		return new IDHANRecord(id, this.#http);
	}

	public async findRecord(sha256: string, signal?: AbortSignal): Promise<IDHANRecord | undefined> {
		const result = await this.#http.json<{ found: boolean, record_id?: number }>(
			'/records/search' + query({sha256}), {signal}
		);
		return result.record_id === undefined ? undefined : this.record(result.record_id);
	}

	public async randomRecord(signal?: AbortSignal): Promise<IDHANRecord> {
		const {record_id} = await this.#http.json<{ record_id: number }>('/records/random', {signal});
		return this.record(record_id);
	}

	public search(options: SearchOptions = {}, signal?: AbortSignal): Promise<SearchResult> {
		return this.#http.json('/search', jsonBody(options, signal));
	}

	/** Yield results as they arrive, with at most one request in flight. */
	public metadataBatches(ids: readonly RecordID[], signal?: AbortSignal): AsyncGenerator<RecordBatch> {
		return metadataBatches(this.#http, ids, signal);
	}

	public async metadata(record_ids: readonly RecordID[], signal?: AbortSignal): Promise<RecordBatch> {
		const result: RecordBatch = {records: [], missing: []};
		for await (const batch of this.metadataBatches(record_ids, signal)) {
			result.records.push(...batch.records);
			result.missing.push(...batch.missing);
		}
		return result;
	}

	public tagDomains(signal?: AbortSignal): Promise<TagDomain[]> {
		return this.#http.json('/tags/domain/list', {signal});
	}

	public tagRelationships(domain: TagDomainID, tag: TagID, signal?: AbortSignal): Promise<DirectTagRelationships> {
		return this.#http.json(`/tags/${domain}/${tag}/relationships`, {signal});
	}

	public directRelationships(owner: RelationshipOwner, tag: TagID, signal?: AbortSignal): Promise<DirectTagRelationships> {
		const path = owner.set_id !== undefined
			? `/tags/relationships/sets/${owner.set_id}/tags/${tag}`
			: `/tags/${owner.tag_domain_id}/${tag}/relationships?domain_only=true`;
		return this.#http.json(path, {signal});
	}

	public listTagRelationships(owner: RelationshipOwner, kind: 'aliases' | 'parents' | 'siblings',
								signal?: AbortSignal): Promise<TagRelationshipPair[]> {
		const scope = owner.set_id === undefined ? `domains/${owner.tag_domain_id}` : `sets/${owner.set_id}`;
		return this.#http.json(`/tags/relationships/${scope}/${kind}`, {signal});
	}

	public editRelationships(owner: RelationshipOwner, action: 'create' | 'remove', edit: RelationshipEdit): Promise<void> {
		return this.#http.update(`/tags/${edit.kind}/${action}` + query(owner), edit.pairs);
	}

	public relationshipSets(tag_domain_id?: TagDomainID, signal?: AbortSignal): Promise<RelationshipSet[]> {
		return this.#http.json('/tags/relationships/sets' + query({tag_domain_id}), {signal});
	}

	public createRelationshipSet(name: string): Promise<NamedRelationshipSet> {
		return this.#http.json('/tags/relationships/sets/create', jsonBody({name}));
	}

	public renameRelationshipSet(set: number, name: string): Promise<NamedRelationshipSet> {
		return this.#http.json(`/tags/relationships/sets/${set}/rename`, jsonBody({name}));
	}

	public async deleteRelationshipSet(set: number): Promise<void> {
		await this.#http.json(`/tags/relationships/sets/${set}/delete`, {method: 'DELETE'});
	}

	public addDomainSets(domain: TagDomainID, set_ids: number[]): Promise<void> {
		return this.#http.update(`/tags/domain/${domain}/sets/add`, {set_ids});
	}

	public removeDomainSets(domain: TagDomainID, set_ids: number[]): Promise<void> {
		return this.#http.update(`/tags/domain/${domain}/sets/remove`, {set_ids});
	}

	public previewRelationships(options: {
		tag_domain_id: TagDomainID;
		tag_ids: TagID[];
		set_ids: number[];
		inspect?: boolean;
		offset?: number;
	}, signal?: AbortSignal): Promise<RelationshipStep[]> {
		return this.#http.json('/tags/relationships/preview' + query(options), {signal});
	}

	public lookupTags(tags: { namespace: string; subtag: string }[], signal?: AbortSignal): Promise<TagID[]> {
		return this.#http.json('/tags/lookup', jsonBody(tags, signal));
	}

	public async createTag(tag: { namespace: string; subtag: string }): Promise<TagID> {
		const [created] = await this.#http.json<{ tag_id: TagID }[]>('/tags/create', jsonBody([tag]));
		if (!created?.tag_id) throw Error('The server did not return a tag ID.');
		return created.tag_id;
	}

	public tagInfo(tag_id: TagID, signal?: AbortSignal): Promise<TagInfo> {
		return this.#http.json('/tags/info' + query({tag_id}), {signal}, {keys: ['storage_count', 'display_count']});
	}

	public autocomplete(tag: string, options: AutocompleteOptions = {}, signal?: AbortSignal): Promise<TagMatch[]> {
		const limit = options.limit === undefined ? undefined : Math.min(options.limit, 256);
		return this.#http.json('/tags/autocomplete' + query({...options, tag, limit}), {signal}, {keys: ['count']});
	}

	public addTags(tag_domain_id: TagDomainID, records: RecordID[], input: { tags: TagInput[] } | {
		sets: TagInput[][]
	}): Promise<void> {
		if ('sets' in input && input.sets.length !== records.length)
			throw new RangeError('Expected one tag set per record');

		records.forEach(checkRecordID);
		return this.#http.update('/records/tags/add' + query({tag_domain_id}), {...input, records});
	}

	public removeTags(tag_domain_id: TagDomainID, records: RecordID[], sets: TagID[][]): Promise<void> {
		if (sets.length !== records.length)
			throw new RangeError('Expected one tag set per record');

		records.forEach(checkRecordID);
		return this.#http.update('/records/tags/remove' + query({tag_domain_id}), {records, sets});
	}

	public async createRecord(sha256: string): Promise<IDHANRecord> {
		const {record_id} = await this.#http.json<{ record_id: number }>('/records/create', jsonBody({sha256}));
		return this.record(record_id);
	}

	public createRecords(sha256: string[]): Promise<RecordID[]> {
		return this.#http.json('/records/create', jsonBody({sha256}));
	}

	public importFile(
		file: Blob | ArrayBuffer,
		options: { filename?: string, force_import?: boolean } = {},
		signal?: AbortSignal
	): Promise<FileImportResult> {
		return this.#http.json('/file/import' + query(options), {
			method: 'POST', headers: {'Content-Type': 'application/octet-stream'}, body: file, signal
		});
	}

	/** Backdate existing imports using Unix timestamps in seconds. */
	public async setImportTimes(
		records: readonly { sha256: string, import_time: number }[],
		signal?: AbortSignal
	): Promise<{ updated: number }> {
		// Match the server's MIN(import_time) per hash before splitting across requests.
		const earliest = new Map<string, number>();
		for (const {sha256, import_time} of records) {
			if (!/^[a-f0-9]{64}$/i.test(sha256) || !Number.isSafeInteger(import_time) || import_time < 0)
				throw new RangeError('Expected a SHA-256 hex string and non-negative Unix seconds');

			const hash = sha256.toLowerCase();
			earliest.set(hash, Math.min(import_time, earliest.get(hash) ?? import_time));
		}

		const entries = Array.from(earliest, ([sha256, import_time]) => ({sha256, import_time}));
		let updated = 0;
		for (let start = 0; start < entries.length; start += importTimeBatchSize) {
			signal?.throwIfAborted?.();
			const batch = entries.slice(start, start + importTimeBatchSize);
			const result = await this.#http.json<{ updated: number }>(
				'/records/import-times', jsonBody({records: batch}, signal)
			);
			updated += result.updated;
		}
		return {updated};
	}

	/** Totals per exact hostname. Bounds are inclusive start and exclusive end in Unix seconds. */
	public bandwidth(
		options: { start?: number; end?: number; seconds?: never } | { seconds: number } = {},
		signal?: AbortSignal
	): Promise<HostBandwidth[]> {
		return this.#http.json('/bandwidth' + query(options), {signal}, {keys: ['bytes_received']});
	}

	public importHistory(options: ImportHistoryOptions = {}): Promise<ImportHistoryResponse> {
		const utc_offset_minutes = options.utc_offset_minutes ?? -new Date().getTimezoneOffset();
		return this.#http.json('/records/stats/imports' + query({...options, utc_offset_minutes}), {}, {
			keys: ['imported', 'imported_size', 'deleted', 'deleted_size', 'total', 'total_size']
		});
	}
}
