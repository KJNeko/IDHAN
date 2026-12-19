import type {RecordID, TagDomainID, TagID, NamespaceID} from './ids.js';

export interface ClientOptions {
	host: string;
	api_key: string;
}

export interface VersionResponse {
	idhan_server_version: { string: string, major: number, minor: number, patch: number },
	idhan_api_version: { string: string, major: number, minor: number, patch: number },
	branch: string,
	commit: string,
	tag: string,
	build: string,
	unsynced: boolean,
	build_on: string
}

export interface ImportHistoryOptions {
	from?: string;
	to?: string;
	utc_offset_minutes?: number;
}

export interface ImportHistoryDay {
	day: string;
	imported: bigint;
	imported_size: bigint;
	deleted: bigint;
	total: bigint;
	/** Net stored bytes at day end. Absent on older servers. */
	total_size?: bigint;
}

export interface ImportHistoryResponse {
	days: ImportHistoryDay[];
}

export type SearchSort = 'filesize' | 'record_creation_time' | 'file_modified_time' | 'file_created_time'
	| 'mime' | 'import_time' | 'hash' | 'random' | 'duration' | 'framerate' | 'has_audio'
	| 'width' | 'height' | 'ratio' | 'num_pixels' | 'num_tags';

export type SearchOptions = ({ tags?: string[], tag_ids?: never } | { tag_ids: TagID[], tags?: never }) & {
	tag_domains?: TagDomainID[];
	include_deleted?: boolean;
	display?: 'storage' | 'display';
	sort?: { by?: SearchSort, order?: 'asc' | 'desc' };
	limit?: number;
	offset?: number;
	return?: ('ids' | 'hashes')[];
	debug?: boolean;
};

export interface SearchResult {
	record_ids?: RecordID[];
	hashes?: string[];
	count: number;
	truncated: boolean;
	query_ms: bigint;
	stats?: {
		step: string;
		kind: string;
		inverted: boolean;
		rows: bigint;
		micros?: bigint;
	}[];
}

export interface TagDomain {
	tag_domain_id: TagDomainID;
	domain_name: string;
}

export interface RelationshipSet {
	set_id: number;
	name: string;
	subscribed: boolean;
}

export interface RelationshipStep {
	kind: 'alias' | 'parent' | 'suppresses' | 'visible' | 'removed';
	tag_id: TagID;
	tag_text: string;
	related_id: TagID;
	related_text: string;
	set_id: number;
}

export interface TagInfo {
	tag_id: TagID;
	namespace: { id: NamespaceID, text: string };
	subtag: { text: string };
	storage_count: bigint;
	display_count: bigint;
	domain_counts: { tag_domain_id: TagDomainID, storage_count: bigint, display_count: bigint }[];
}

export interface AutocompleteOptions {
	limit?: number;
	include_unused?: boolean;
	tag_domains?: TagDomainID[];
	tag_display_type?: 'storage' | 'display';
}

export interface TagMatch {
	tag_id: TagID;
	tag_text: string;
	count: bigint;
	similarity: number;
}

export type FileImportResult = {
	status: 1 | 2;
	record_id: RecordID;
	record: { id: RecordID };
	file: {
		import_time: number | null;
		import_time_human: string | null;
		deleted_time: number | null;
		deleted_time_human: string | null;
	};
} | {
	status: 3;
	record_id: RecordID;
	cluster_delete_time: number | null;
} | {
	status: 4;
	reason: string;
	reason_id: number;
};
