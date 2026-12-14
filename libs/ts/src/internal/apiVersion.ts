import type {Http} from '../Http.js';

export type ApiVersion = readonly [major: number, minor: number, patch: number];

function compare(a: ApiVersion, b: ApiVersion): number {
	return a[0] - b[0] || a[1] - b[1] || a[2] - b[2];
}

/** Select the newest applicable implementation for one operation. */
export function versioned<T>(
	baseline: T,
	...changes: { since: ApiVersion, use: NoInfer<T> }[]
): (http: Http) => Promise<T> {
	const newestFirst = changes.sort((a, b) => compare(b.since, a.since));
	return async http => {
		if (!newestFirst.length)
			return baseline;

		const version = await http.apiVersion();
		return newestFirst.find(change => compare(version, change.since) >= 0)?.use ?? baseline;
	};
}
