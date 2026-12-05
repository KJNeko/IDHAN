declare const idhan: {
	parseHttpUrl(input: string): string | null;
};

/** Return the normalized absolute HTTP(S) URL, or null if the downloader cannot use it. */
export function parseHttpUrl(input: string): string | null {
	return idhan.parseHttpUrl(input);
}

/** Normalize and deduplicate absolute HTTP(S) URLs, skipping unsupported or malformed links. */
export function collectHttpUrls(inputs: Iterable<string>): string[] {
	const urls = new Set<string>();
	for (const input of inputs) {
		const url = parseHttpUrl(input);
		if (url !== null) {
			urls.add(url);
		}
	}

	return [...urls];
}
