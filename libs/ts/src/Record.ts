import type {RecordID, NoteID, TagID, TagDomainID, NamespaceID} from './ids.js';
import {checkRecordID} from './internal/integers.js';
import {Http, query} from './Http.js';
import {fetchRecordInfo, scanMetadata} from './internal/recordMetadata.js';
import type {RecordInfo} from './RecordInfo.js';

export interface RecordNote {
	note_id: NoteID;
	text: string;
}

/** A text box over the image, in pixels of the original file. */
export interface RecordAnnotation {
	/** The post it was imported from, or null when that URL was removed. */
	post_url: string | null;
	top_left_x: number;
	top_left_y: number;
	width: number;
	height: number;
	/** May contain the source site's HTML. Never render it unsanitized. */
	text: string;
}

export type TagInput = TagID | string | { namespace: string | NamespaceID, subtag: string };

export interface RecordDomainTags {
	tag_domain_id: TagDomainID;
	tag_ids: TagID[];
}

export interface TagProvenance {
	tag_id: TagID;
	tag_domain_id: TagDomainID;
	explicit: boolean;
	aliased_from: TagID[];
	inherited_from: TagID[];
}

export interface RecordRelationships {
	alternatives: RecordID[];
	inferior: RecordID[];
	superior: RecordID[];
}

export interface SimilarOptions {
	distance?: number;
	limit?: number;
	include_related?: boolean;
	include_unrelated?: boolean;
}

export interface SimilarRecords extends Required<SimilarOptions> {
	record_id: RecordID;
	results: { record_id: RecordID, distance: number, unrelated: boolean }[];
	truncated: boolean;
}

export class IDHANRecord {
	private readonly path: string;
	readonly #http: Http;

	constructor(public readonly id: RecordID, http: Http) {
		checkRecordID(id);

		this.#http = http;
		this.path = `/records/${id}`;
	}

	public info(signal?: AbortSignal): Promise<RecordInfo> {
		return fetchRecordInfo(this.#http, this.id, signal);
	}

	public scanMetadata(): Promise<RecordInfo> {
		return scanMetadata(this.#http, this.id);
	}

	/** Authenticated sources for native loaders that stream media themselves. */
	public thumbnailSource(size: number) {
		return this.#http.source(this.path + '/thumbnail' + query({size}));
	}

	public fileSource() {
		return this.#http.source(this.path + '/file');
	}

	public async thumbnail(options: { size?: number, regenerate?: boolean } = {}, signal?: AbortSignal): Promise<Blob> {
		const response = await this.#http.response(this.path + '/thumbnail' + query(options), {signal});
		return response.blob();
	}

	/** Keep the response stream available for large files. */
	public file(options: { download?: boolean } = {}, signal?: AbortSignal): Promise<Response> {
		return this.#http.response(this.path + '/file' + query(options), {signal});
	}

	public deleteFile(): Promise<{ deleted: boolean }> {
		return this.#http.json(this.path + '/file', {method: 'DELETE'});
	}

	public notes(signal?: AbortSignal): Promise<RecordNote[]> {
		return this.#http.json(this.path + '/notes', {signal});
	}

	public addNote(text: string): Promise<RecordNote[]> {
		return this.#http.json(this.path + '/add_note', {
			method: 'POST', headers: {'Content-Type': 'text/plain'}, body: text
		});
	}

	public removeNote(note_id: NoteID): Promise<RecordNote[]> {
		if (!Number.isInteger(note_id) || note_id < 1)
			throw new RangeError('note_id must be a positive integer');

		return this.#http.json(`${this.path}/remove_note/${note_id}`, {method: 'DELETE'});
	}

	public annotations(signal?: AbortSignal): Promise<RecordAnnotation[]> {
		return this.#http.json(this.path + '/annotations', {signal});
	}

	public urls(signal?: AbortSignal): Promise<string[]> {
		return this.#http.json(this.path + '/urls', {signal});
	}

	public addUrls(urls: string[]): Promise<void> {
		return this.#http.update(this.path + '/urls/add', {urls});
	}

	public removeUrls(urls: string[]): Promise<void> {
		return this.#http.update(this.path + '/urls/remove', {urls});
	}

	public tags(signal?: AbortSignal): Promise<RecordDomainTags[]> {
		return this.#http.json(this.path + '/tags', {signal});
	}

	public activeTags(signal?: AbortSignal): Promise<RecordDomainTags[]> {
		return this.#http.json(this.path + '/tags/active', {signal});
	}

	public tagProvenance(signal?: AbortSignal): Promise<TagProvenance[]> {
		return this.#http.json(this.path + '/tags/active/verbose', {signal});
	}

	public addTags(tag_domain_id: TagDomainID, tags: TagInput[]): Promise<void> {
		return this.#http.update(this.path + '/tags/add' + query({tag_domain_id}), tags);
	}

	public removeTags(tag_domain_id: TagDomainID, tag_ids: TagID[]): Promise<void> {
		return this.#http.update(this.path + '/tags/remove' + query({tag_domain_id}), tag_ids);
	}

	public relationships(signal?: AbortSignal): Promise<RecordRelationships> {
		return this.#http.json(`/relationships/${this.id}`, {signal});
	}

	public similar(options: SimilarOptions = {}, signal?: AbortSignal): Promise<SimilarRecords> {
		const limit = options.limit === undefined ? undefined : Math.min(options.limit, 1024);
		return this.#http.json(`/relationships/${this.id}/similar` + query({...options, limit}), {signal});
	}
}
