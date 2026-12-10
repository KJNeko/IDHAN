export type Keyed<T> = Record<string, T>;

export type RemoveTree = { [key: string]: RemoveTree | null };

export type DeepPartial<T> = T extends object ? { [K in keyof T]?: DeepPartial<T[K]> } : T;

type Tree = Record<string, unknown>;

function isTree(value: unknown): value is Tree {
	return typeof value === "object" && value !== null && !Array.isArray(value);
}

function merge(target: Tree, source: Tree): Tree {
	const next = {...target};
	for (const [key, value] of Object.entries(source)) {
		const existing = next[key];
		next[key] = isTree(value) && isTree(existing) ? merge(existing, value) : value;
	}
	return next;
}

function prune(target: Tree, removal: Tree): Tree {
	const next = {...target};
	for (const [key, value] of Object.entries(removal)) {
		const existing = next[key];
		if (value === null)
			delete next[key];
		else if (isTree(value) && isTree(existing))
			next[key] = prune(existing, value);
	}
	return next;
}

export function applyPartial<T>(previous: T | undefined, changes: DeepPartial<T>): T {
	const {partial, remove, ...update} = changes as Tree;
	void partial;

	const base = (previous ?? {}) as Tree;
	const pruned = isTree(remove) ? prune(base, remove) : base;
	return merge(pruned, update) as T;
}

export function deletedIds(removed: unknown, updated: unknown): number[] {
	if (!isTree(removed))
		return [];

	const readded = isTree(updated) ? updated : {};
	return Object.entries(removed)
	.filter(([id, value]) => value === null && readded[id] === undefined)
	.map(([id]) => Number(id));
}
