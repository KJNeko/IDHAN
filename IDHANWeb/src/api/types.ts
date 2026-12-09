export interface SemVer {
	major: number;
	minor: number;
	patch: number;
	string: string;
}

export interface VersionInfo {
	idhan_server_version: SemVer;
	idhan_api_version: SemVer;
	hydrus_api_version: number;
	hydrus_version: number;
	branch: string;
	commit: string;
	build: string;
}

export interface KeyCheck {
	authenticated: boolean;
}

export type SortOrder = 'asc' | 'desc';

export interface SearchRequest {
	tags?: string[];
	tag_ids?: number[];
	tag_domains?: number[];
	/** Include files marked as explicitly deleted. Defaults to false. */
	include_deleted?: boolean;
	display?: 'display' | 'storage';
	sort?: { by: string; order: SortOrder };
	/** Omit both to get the full ordered id set (the grid's default). */
	limit?: number;
	offset?: number;
	/** Ask the server to return per-step row counts in `stats`. Always written to its debug log regardless. */
	debug?: boolean;
}

/**
 * `fetch` is one term's query and `rows` is what the database returned for it. `fold` is that same
 * term combined into the running result, carrying the *same* `step` label as its fetch, and `rows`
 * is what survived. `page` is the window actually returned.
 */
export type SearchStepKind = 'fetch' | 'fold' | 'page';

export interface SearchStep {
	step: string;
	rows: number;
	kind: SearchStepKind;
	/** When true, `rows` counts what is excluded rather than what matched. */
	inverted: boolean;
	/** Present on fetch and page steps only; folds are in-memory merges. */
	micros?: number;
}

export interface SearchResponse {
	record_ids: number[];
	count: number;
	truncated: boolean;
	query_ms: number;
	/** Only present when the request set `debug`. */
	stats?: SearchStep[];
}

export interface MetadataRequest {
	record_ids: number[];
}

/**
 * One record's metadata, identical in shape to GET /records/{id}/info.
 *
 * Only `record_id` and `hashes` are always present. A record with no file stops there; an unparsed
 * one adds `parsed: false`; everything past `simple_type` depends on which category the file is.
 */
export interface RecordTag {
	domain: string;
	/** Full `namespace:subtag` text. */
	text: string;
}

export interface RecordMetadata {
	record_id: number;
	hashes: { sha256: string };

	/** Applied tags, with aliases, siblings and parents already resolved. Absent on older servers. */
	tags?: RecordTag[];
	/** Source URLs associated with the record, e.g. by the downloader. Absent on older servers. */
	urls?: string[];

	/** Absent when the record has no file at all. */
	size?: number;
	mime?: string;
	extension?: string;
	/** The file's own last-write time as Unix microseconds. */
	file_mtime?: number;
	/** The file's own birth time as Unix microseconds. Absent when the filesystem records none. */
	file_ctime?: number;

	/** False when no module has produced metadata for this record yet. */
	parsed?: boolean;
	simple_type?: SimpleType;
	extra?: Record<string, unknown> | null;

	/** image, video, animation, image_project. */
	width?: number;
	height?: number;
	/** image, image_project, audio. */
	channels?: number;
	/** Lowercase 64-bit perceptual hash for static raster images. */
	phash?: string;
	/**
	 * image. Embedded metadata blocks the file carries. Absent, rather than false, on an image
	 * parsed before they were looked for.
	 */
	has_exif?: boolean;
	has_gps?: boolean;
	has_xmp?: boolean;
	has_iptc?: boolean;
	has_icc_profile?: boolean;
	/** image. Absent when encoding information is unavailable or has not been parsed. */
	lossless?: boolean;
	/** image. IJG 1-100 quality estimated from the quantization tables. JPEG only. */
	quality?: number;
	/** image. '4:4:4', '4:2:2', '4:4:0', '4:2:0' or 'greyscale'. JPEG only. */
	chroma_subsampling?: string;
	/** image. JPEG progressive-scan flag; absent when unavailable. */
	progressive?: boolean;
	/** image. Sanitized JPEG COM text. Empty if no text was retained; absent if not parsed. */
	comment?: string;
	/** image_project. */
	layers?: number;

	/** video, animation, audio. */
	duration?: number;
	/** video, audio. */
	bitrate?: number;
	/** video. */
	framerate?: number;
	has_audio?: boolean;
	/** audio. */
	sample_rate?: number;
	/** animation. */
	frame_count?: number;
	loops?: boolean;

	/** archive. */
	archive_id?: number;
	encrypted?: boolean;
	file_count?: number;

	[key: string]: unknown;
}

export type SimpleType = 'none' | 'image' | 'video' | 'animation' | 'audio' | 'archive' | 'image_project';

export interface MetadataResponse {
	records: RecordMetadata[];
	missing: number[];
}

/** Duplicate and alternative neighbours of one record (GET /relationships/{record_id}). */
export interface FileRelationships {
	/** Immediate inferior links, ordered by record ID. */
	inferior: number[];
	/** The immediate superior, or an empty array at a chain's root. */
	superior: number[];
	/** Alternative chain roots inherited through this record's root, ordered by record ID. */
	alternatives: number[];
}

export interface ClearedRelationship {
	duplicate_removed: boolean;
	alternative_removed: boolean;
}

/** A close pair no one has ruled on yet (GET /relationships/duplicates/undecided). */
export interface UndecidedPair {
	record_id_a: number;
	record_id_b: number;
	/** Differing bits between the two perceptual hashes. */
	distance: number;
}

export interface UndecidedDuplicate {
	/** The maximum distance that was searched, echoed back. */
	distance: number;
	/** Null once every pair within the distance has been ruled on. */
	pair: UndecidedPair | null;
	/** Includes `pair`, followed by queued pairs in response order, up to `limit`. */
	pairs: UndecidedPair[];
}

/** One record within a perceptual-hash distance of the probe. */
export interface SimilarRecord {
	record_id: number;
	/** Differing bits between this record's perceptual hash and the probe's; 0 is a pixel-identical match. */
	distance: number;
	/** This pair was marked a coincidental lookalike, so it only appears when include_unrelated is set. */
	unrelated: boolean;
}

export interface SimilarRecords {
	record_id: number;
	/** The distance that was searched, echoed back. */
	distance: number;
	limit: number;
	/** Records marked unrelated to the probe were kept in the results. */
	include_unrelated: boolean;
	/** Records already related to the probe were kept in the results. */
	include_related: boolean;
	/** The limit cut the results short, so more records may sit within the distance. */
	truncated: boolean;
	/** Nearest first, then by record id. Never contains the probe itself. */
	results: SimilarRecord[];
}

export interface AutocompleteOptions {
	/** Single-domain convenience; domains takes precedence when supplied. */
	domain?: number;
	/** Empty or omitted selects all domains. Counts use the largest selected domain count. */
	domains?: readonly number[];
	display?: 'display' | 'storage';
	includeUnused?: boolean;
	limit?: number;
}

export interface AutocompleteResult {
	tag_id: number;
	text: string;
	/** Largest estimated usage count across the selected domains in the requested mode. */
	count?: number;
	/** Trigram similarity to the query, server-ranked. Present for server results, absent for cache reuse. */
	similarity?: number;
}

export type DownloaderSecretValue = string | number | boolean | null;
/** A null host removes its secrets; an object replaces them. */
export type DownloaderSecrets = Record<string, { [key: string]: DownloaderSecretValue } | null>;

export interface TagDomain {
	tag_domain_id: number;
	domain_name: string;
}

/**
 * One active tag on a record with its provenance (GET /records/{id}/tags/active/verbose). Carries tag
 * ids only; resolve them via GET /tags/{id}/info. `aliased_from` and `inherited_from` are the ids
 * this tag was derived from, through a sibling/alias or a parent respectively.
 */
export interface VerboseTag {
	tag_id: number;
	tag_domain_id: number;
	explicit: boolean;
	aliased_from: number[];
	inherited_from: number[];
}

export interface TagDomainCounts {
	tag_domain_id: number;
	storage_count: number;
	display_count: number;
}

export interface TagInfo {
	tag_id: number;
	namespace: { id: number; text: string };
	subtag: { text: string };
	storage_count: number;
	display_count: number;
	domain_counts: TagDomainCounts[];
}

/**
 * A tag's relationships within one domain (GET /tags/{domain_id}/{tag_id}/relationships), as ids.
 * `parents` and `children` are the two directions of the parent relation. `aliases` are tags that
 * alias to this one, `aliased` the tags this one aliases to.
 */
export interface TagRelationships {
	parents: number[];
	children: number[];
	older_siblings: number[];
	younger_siblings: number[];
	aliases: number[];
	aliased: number[];
}

/**
 * GET /mime: every mime id in the table mapped to the name it reports, keyed by the id as a string.
 * Many-to-one, so it cannot be inverted: a Pixiv Ugoira (5002) reports "application/zip" just as
 * APPLICATION_ZIP (5000) does.
 */
export type MimeMap = Record<string, string>;

/** One row of a mime breakdown (count + total bytes). `mime` is null for files not yet obtained. */
export interface MimeCount {
	mime: string | null;
	count: number;
	bytes: number;
}

/**
 * Aggregate database counts (GET /db/stats). `mappings` is normally a reltuples estimate over the
 * partitioned tag_mappings table, since an exact COUNT would be a full scan; the server falls back to
 * an exact count if the table has not been analysed yet. `mappings_estimated` says which was used.
 */
export interface DatabaseStats {
	records: number;
	tags: number;
	mappings: number;
	/** True when `mappings` is a reltuples estimate rather than an exact count. */
	mappings_estimated: boolean;
	clusters: number;
}

export interface StorageNode {
	name: string;
	value: number;
	children?: StorageNode[];
}

export interface JobStatus {
	job_id: number;
	job_name?: string;
	status: string;
	continuous?: boolean;
	completed: boolean;
	start_time?: number;
	end_time?: number;
	error?: string;
	progress?: unknown;
	response?: unknown;
}

/** What a job-dispatching endpoint answers with; subscribe to `job.status` on `/events` for progress. */
export interface JobDispatch {
	job_id: number;
	status: string;
	/** Records the job was scoped to, when the endpoint takes a record list. */
	record_count?: number;
}

export interface DownloaderOAuthProvider {
	parser: string;
	hostname: string;
	setup_instructions?: string | null;
}

export interface DownloaderOAuthAttempt {
	id: string;
	authorization_url: string;
	callback_url: string;
}

export interface DownloaderSecretHosts {
	hostnames: string[];
}

export interface DownloaderGeneratorParameter {
	key: string;
	name: string;
	type: string;
	optional: boolean;
	default_value?: string | number;
	pattern?: string;
	minimum?: number;
	maximum?: number;
}

export interface DownloaderGenerator {
	/** Matches the `generator` field of a subscription group. */
	key: string;
	parser: string;
	generator: string;
	parameters: DownloaderGeneratorParameter[];
	sites: string[];
}

export type GeneratorParameters = Record<string, string | number>;

export interface GeneratorRequest {
	parser: string;
	generator: string;
	site_id?: string | null;
	params?: GeneratorParameters;
}

export interface DownloadSessionWork {
	urls?: string[];
	generators?: GeneratorRequest[];
}

export interface DownloadSessionStatus {
	id: number;
	name: string;
	is_subscription: boolean;
	active: boolean;
	pending: number;
	running: number;
	completed: number;
	failed: number;
	canceled: number;
	skipped: number;
}

export interface DownloadSessionRecord {
	record_id: number;
	imported_time: number | null;
	existing: boolean | null;
}

/** Timestamps are Unix seconds. */
export interface DownloadSessionItem {
	id: number;
	parent_id: number | null;
	status: string;
	created_at: number;
	finished_at: number | null;
	error_message: string | null;
	url: string | null;
	tags: unknown;
	generator_invocation: unknown;
	record_ids: DownloadSessionRecord[];
}

export interface DownloadSessionDetails {
	session: DownloadSessionStatus;
	items?: DownloadSessionItem[];
}

/** Timestamps are Unix seconds. */
export interface SubscriptionStatus {
	id: number;
	parameters: GeneratorParameters;
	enabled: boolean;
	dead: boolean;
	run_requested: boolean;
	initial_sync_complete: boolean;
	next_run_at: number;
	session_id: number | null;
	active: boolean;
	/** Due for a check or initial sync and waiting to start. */
	pending: boolean;
	last_finished_at: number | null;
	last_error: string | null;
	record_ids: number[];
}

export interface SubscriptionGroup {
	id: number;
	name: string;
	generator: string;
	site_id: string | null;
	interval_seconds: number;
	target_files_per_check: number;
	max_running: number;
	idle_seconds: number;
	/** When the idle period after the group's last run ends, while it is still idling. */
	idle_until: number | null;
	enabled: boolean;
	items: SubscriptionStatus[];
}

export interface SubscriptionGroupCreate {
	name: string;
	parser: string;
	generator: string;
	site_id?: string | null;
	interval_seconds: number;
	target_files_per_check?: number;
	max_running: number;
	idle_seconds: number;
	enabled: boolean;
}

export interface SubscriptionGroupUpdate {
	name?: string;
	/** An empty string lets a generator with one site choose it automatically. */
	site_id?: string;
	interval_seconds?: number;
	target_files_per_check?: number;
	max_running?: number;
	idle_seconds?: number;
	enabled?: boolean;
}

export interface SubscriptionCreate {
	parameters: GeneratorParameters;
	enabled: boolean;
}

export interface SubscriptionUpdate {
	parameters?: GeneratorParameters;
	enabled?: boolean;
}

/** A subscription that files downloaded outside a subscription recommended. */
export interface SubscriptionRecommendation {
	id: number;
	/** Matches the generator field of a subscription group. */
	generator: string;
	site_id: string;
	parameters: GeneratorParameters;
	label: string | null;
	disabled: boolean;
	/** Newest first. */
	record_ids: number[];
}
