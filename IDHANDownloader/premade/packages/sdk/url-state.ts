export interface UrlState {
	readonly type: "direct" | "post" | "unknown";
	readonly seen: boolean;
	readonly previouslyImported: boolean;
	/** True when a previously imported direct URL still has a file on disk. */
	readonly imported: boolean;
}

declare const idhan: {
	fetchUrlState(url: string): Promise<UrlState>;
};

export function fetchUrlState(url: string | URL): Promise<UrlState> {
	return idhan.fetchUrlState(typeof url === "string" ? url : url.href);
}
