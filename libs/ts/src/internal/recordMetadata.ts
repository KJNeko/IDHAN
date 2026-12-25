import {checkRecordID, type IntegerFields} from './integers.js';
import type {SubscriptionState} from '../Subscriptions.js';
import type {RecordID} from '../ids.js';
import {versioned} from './apiVersion.js';
import {type Http, jsonBody} from '../Http.js';
import type {RecordBatch, RecordInfo, RecordMedia} from '../RecordInfo.js';

const integerFields: IntegerFields = {
	keys: ['size', 'file_mtime', 'file_ctime', 'imported_at', 'file_count'],
	include: parent => 'record_id' in parent && 'hashes' in parent
};

// Only the fields consumed by the SDK. Keep these independent of the public models.
interface RecordResponse {
	record_id: number;
	hashes: { sha256: string };
	archive_ids: number[];
	subscription_ids?: number[];
	subscriptions?: { id: number, group_id: number, group_name: string, parameters: SubscriptionState['parameters'] }[];
	archive_records?: {archive_id: number, record_id: number}[];
	tags: { domain: string, text: string }[];
	urls: string[];

	size?: bigint;
	mime?: string;
	extension?: string;
	file_mtime?: bigint;
	file_ctime?: bigint;
	imported_at?: bigint;
	parsed?: boolean;
	simple_type?: string;
	extra?: Record<string, unknown>;

	width?: number;
	height?: number;
	channels?: number;
	phash?: string;
	has_exif?: boolean;
	has_gps?: boolean;
	has_xmp?: boolean;
	has_iptc?: boolean;
	has_icc_profile?: boolean;
	lossless?: boolean;
	quality?: number;
	chroma_subsampling?: string;
	progressive?: boolean;
	comment?: string;
	layers?: number;

	duration?: number;
	bitrate?: number;
	framerate?: number;
	has_audio?: boolean;
	sample_rate?: number;
	frame_count?: number;
	loops?: boolean;

	archive_id?: number;
	encrypted?: boolean;
	file_count?: bigint;
}

// A parser can identify the type before the corresponding media details are available.
function mediaInfo(raw: RecordResponse): RecordMedia | undefined {
	const {simple_type: type, width, height, channels, duration, bitrate} = raw;
	if (type === 'audio') {
		const {sample_rate: sampleRate} = raw;
		if (duration != null && bitrate != null && channels != null && sampleRate != null)
			return {type, duration, bitrate, channels, sampleRate};
		return;
	}

	if (width == null || height == null)
		return;

	switch (type) {
		case 'image':
			if (channels == null) return;
			return {
				type, width, height, channels,
				perceptualHash: raw.phash,
				hasExif: raw.has_exif,
				hasGps: raw.has_gps,
				hasXmp: raw.has_xmp,
				hasIptc: raw.has_iptc,
				hasIccProfile: raw.has_icc_profile,
				lossless: raw.lossless,
				quality: raw.quality,
				chromaSubsampling: raw.chroma_subsampling,
				progressive: raw.progressive,
				comment: raw.comment
			};
		case 'image_project':
			if (channels == null || raw.layers == null) return;
			return {type: 'imageProject', width, height, channels, layers: raw.layers};
		case 'video':
			if (duration == null || bitrate == null || raw.framerate == null || raw.has_audio == null) return;
			return {type, width, height, duration, bitrate, frameRate: raw.framerate, hasAudio: raw.has_audio};
		case 'animation':
			if (duration == null || raw.frame_count == null || raw.loops == null) return;
			return {type, width, height, duration, frameCount: raw.frame_count, loops: raw.loops};
	}
}

function fileDate(microseconds?: bigint): Date | undefined {
	return microseconds == null ? undefined : new Date(Number(microseconds / 1000n));
}

const structuredFields = new Set([
	'record_id', 'hashes', 'archive_ids', 'archive_records', 'subscription_ids', 'subscriptions', 'tags', 'urls', 'size',
	'mime', 'extension', 'file_mtime', 'file_ctime', 'imported_at', 'parsed', 'simple_type',
	'extra', 'width', 'height', 'channels', 'phash', 'has_exif',
	'has_gps', 'has_xmp', 'has_iptc', 'has_icc_profile', 'lossless', 'quality',
	'chroma_subsampling', 'progressive', 'comment', 'layers', 'duration', 'bitrate',
	'framerate', 'has_audio', 'sample_rate', 'frame_count', 'loops', 'archive_id',
	'encrypted', 'file_count',
]);

function displayFields(values: object, exclude?: Set<string>): [string, string][] {
	return Object.entries(values)
	.filter(([key, value]) => !exclude?.has(key) && value != null && value !== '')
	.map(([key, value]) => [key.replace(/_/g, ' '), typeof value === 'string' ? value : JSON.stringify(value)]);
}

function recordInfo(raw: RecordResponse): RecordInfo {
	const info: RecordInfo = {
		id: raw.record_id,
		sha256: raw.hashes.sha256,
		archiveIds: raw.archive_ids,
		subscriptionIds: raw.subscription_ids ?? [],
		subscriptions: raw.subscriptions?.map(({id, group_id, group_name, parameters}) => ({
			id, groupId: group_id, groupName: group_name, parameters
		})),
		archiveRecords: raw.archive_records?.map(({archive_id, record_id}) => ({
			archiveId: archive_id,
			recordId: record_id
		})),
		tags: raw.tags.map(({domain, text}) => ({domain, text})),
		urls: raw.urls
	};

	const {size, mime, extension, file_mtime, file_ctime, imported_at, parsed} = raw;
	if (size != null || mime != null || extension != null || file_mtime != null || file_ctime != null || imported_at != null || parsed != null) {
		info.file = {
			sizeBytes: size,
			mimeType: mime,
			extension,
			modifiedAt: fileDate(file_mtime),
			createdAt: fileDate(file_ctime),
			importedAt: fileDate(imported_at),
			parsed
		};
	}

	const {archive_id, encrypted, file_count} = raw;
	if (archive_id != null && encrypted != null && file_count != null)
		info.archive = {id: archive_id, encrypted, fileCount: file_count};

	const media = mediaInfo(raw);
	if (media) info.media = media;
	if (raw.simple_type) info.kind = raw.simple_type;
	if (raw.extra) info.parserFields = displayFields(raw.extra);
	const other = displayFields(raw, structuredFields);
	if (other.length) info.otherFields = other;
	return info;
}

async function readInfo(http: Http, id: number, signal?: AbortSignal): Promise<RecordInfo> {
	const response = await http.json<RecordResponse>(`/records/${id}/info`, {signal}, integerFields);
	return recordInfo(response);
}

async function scanInfo(http: Http, id: number): Promise<RecordInfo> {
	const response = await http.json<RecordResponse>(`/records/${id}/metadata/scan`, {method: 'POST'}, integerFields);
	return recordInfo(response);
}

async function* readBatches(
	http: Http, ids: readonly RecordID[], signal?: AbortSignal
): AsyncGenerator<RecordBatch> {
	const batchSize = 1000;
	for (let start = 0; start < ids.length; start += batchSize) {
		signal?.throwIfAborted?.();
		const record_ids = ids.slice(start, start + batchSize);
		const {records, missing} = await http.json<{ records: RecordResponse[], missing: number[] }>(
			'/records/metadata', jsonBody({record_ids}, signal), integerFields
		);
		yield {records: records.map(recordInfo), missing};
	}
}

// Each source returns public models, so replacements can combine multiple endpoints.
const infoSource = versioned(readInfo);
const scanSource = versioned(scanInfo);
const batchSource = versioned(readBatches);

export async function fetchRecordInfo(http: Http, id: number, signal?: AbortSignal): Promise<RecordInfo> {
	signal?.throwIfAborted?.();
	const read = await infoSource(http);
	return read(http, id, signal);
}

export async function scanMetadata(http: Http, id: number): Promise<RecordInfo> {
	const scan = await scanSource(http);
	return scan(http, id);
}

export async function* metadataBatches(
	http: Http, ids: readonly RecordID[], signal?: AbortSignal
): AsyncGenerator<RecordBatch> {
	if (!ids.length) return;
	signal?.throwIfAborted?.();
	ids.forEach(checkRecordID);
	const batches = await batchSource(http);
	yield* batches(http, ids, signal);
}
