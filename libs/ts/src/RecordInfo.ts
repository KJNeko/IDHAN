import type {SubscriptionState} from './Subscriptions.js';
import type {ArchiveID, RecordID} from './ids.js';

/** A snapshot of a record, independent of how the server stores or serializes it. */
export interface RecordInfo {
	id: RecordID;
	sha256: string;
	archiveIds: ArchiveID[];
	subscriptionIds: number[];
	/** Group and source details supplied by single-record lookups. */
	subscriptions?: {
		id: number;
		groupId: number;
		groupName: string;
		parameters: SubscriptionState['parameters'];
	}[];
	/** Resolved containing records, when supplied by a single-record lookup. */
	archiveRecords?: {archiveId: ArchiveID; recordId: RecordID}[];
	tags: RecordTag[];
	urls: string[];
	file?: RecordFileInfo;
	media?: RecordMedia;
	archive?: RecordArchiveInfo;
	/** Display-only details outside the structured model. */
	parserFields?: [string, string][];
	otherFields?: [string, string][];
	kind?: string;
}

export interface RecordTag {
	domain: string;
	text: string;
}

export interface RecordBatch {
	records: RecordInfo[];
	missing: RecordID[];
}

export interface RecordFileInfo {
	sizeBytes?: bigint;
	mimeType?: string;
	extension?: string;
	modifiedAt?: Date;
	createdAt?: Date;
	importedAt?: Date;
	parsed?: boolean;
}

export interface RecordArchiveInfo {
	id: ArchiveID;
	encrypted: boolean;
	fileCount: bigint;
}

interface Dimensions {
	width: number;
	height: number;
}

export interface ImageInfo extends Dimensions {
	type: 'image';
	channels: number;
	perceptualHash?: string;
	hasExif?: boolean;
	hasGps?: boolean;
	hasXmp?: boolean;
	hasIptc?: boolean;
	hasIccProfile?: boolean;
	lossless?: boolean;
	quality?: number;
	chromaSubsampling?: string;
	progressive?: boolean;
	comment?: string;
}

export interface ImageProjectInfo extends Dimensions {
	type: 'imageProject';
	channels: number;
	layers: number;
}

export interface VideoInfo extends Dimensions {
	type: 'video';
	duration: number;
	bitrate: number;
	frameRate: number;
	hasAudio: boolean;
}

export interface AudioInfo {
	type: 'audio';
	duration: number;
	bitrate: number;
	channels: number;
	sampleRate: number;
}

export interface AnimationInfo extends Dimensions {
	type: 'animation';
	duration: number;
	frameCount: number;
	loops: boolean;
}

export type RecordMedia = ImageInfo | ImageProjectInfo | VideoInfo | AudioInfo | AnimationInfo;
