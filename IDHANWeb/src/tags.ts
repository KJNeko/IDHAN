import type {IDHANClient, TagMatch} from '@idhan/client';

export function tagParts(text: string) {
	const separator = text.indexOf(':');
	return {namespace: separator < 0 ? '' : text.slice(0, separator), subtag: text.slice(separator + 1)};
}

export function tagOrder(colors: ReadonlyMap<string, string>) {
	const priority = ['creator', 'character'].filter(name => colors.has(name));
	const others = [...colors.keys()].filter(name => !priority.includes(name)).sort((a, b) => a.localeCompare(b));
	const ranks = new Map([...priority, ...others].map((name, index) => [name, index]));

	function rank(text: string) {
		return ranks.get(tagParts(text).namespace.toLowerCase()) ?? ranks.size;
	}

	const resultPriority = ['creator', 'artist', 'series', 'meta', 'medium'];

	function resultRank(text: string) {
		const index = resultPriority.indexOf(tagParts(text).namespace.toLowerCase());
		return index < 0 ? resultPriority.length + rank(text) : index;
	}

	function compareTags(a: string, b: string) {
		return rank(a) - rank(b) || a.localeCompare(b);
	}

	function compareMatches(a: TagMatch, b: TagMatch) {
		if (a.count !== b.count) return a.count > b.count ? -1 : 1;
		return compareTags(a.tag_text, b.tag_text);
	}

	return {compareTags, compareMatches, resultRank};
}

export async function tagName(client: IDHANClient, id: number, signal: AbortSignal) {
	const info = await client.tagInfo(id, signal);
	return [info.namespace.text, info.subtag.text].filter(Boolean).join(':');
}
