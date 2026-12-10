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
