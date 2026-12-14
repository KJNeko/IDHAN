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
	imported: number;
	imported_size: number;
	deleted: number;
	total: number;
}

export interface ImportHistoryResponse {
	days: ImportHistoryDay[];
}
