declare const idhan: {
	parseHttpUrl(input: string): string | null;
};

export function parseHttpUrl(input: string): URL | null {
	const url = idhan.parseHttpUrl(input);
	return url === null ? null : new URL(url);
}

export function collectHttpUrls(inputs: Iterable<string>): URL[] {
	const urls = new Map<string, URL>();
	for (const input of inputs) {
		const url = parseHttpUrl(input);
		if (url !== null) {
			urls.set(url.href, url);
		}
	}

	return [...urls.values()];
}

export function filename(url: URL): string {
	return url.pathname.slice(url.pathname.lastIndexOf("/") + 1);
}
