export interface UrlState {
	readonly type: "direct" | "post" | "unknown";
	readonly seen: boolean;
	readonly previouslyImported: boolean;
	readonly imported: boolean;
}

declare const idhan: {
	fetchUrlState(url: string): Promise<UrlState>;
};

/** @deprecated Use session.urlInfo(url) inside a generator. */
export function fetchUrlState(url: URL): Promise<UrlState> {
	return idhan.fetchUrlState(url.href);
}
