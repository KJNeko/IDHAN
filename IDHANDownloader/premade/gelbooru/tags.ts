import type {Session} from "../packages/sdk/session.js";
import {type GelbooruApi, type Post, TAG_BATCH_SIZE} from "./api.js";

const namespaces: Readonly<Partial<Record<number, string>>> = {
	1: "creator",
	2: "series",
	3: "copyright",
	4: "character",
	5: "meta",
};

export async function tagTypes(
	context: Session,
	api: GelbooruApi,
	names: readonly string[],
): Promise<Map<string, number>> {
	const types = new Map<string, number>();
	const missing: string[] = [];

	for (const name of new Set(names)) {
		const cached = context.kv.get<number>(api.site.origin + ":tag-type:" + name);

		if (cached === undefined) {
			missing.push(name);
			continue;
		}

		types.set(name, cached);
	}

	for (let index = 0; index < missing.length; index += TAG_BATCH_SIZE) {
		const batch = missing.slice(index, index + TAG_BATCH_SIZE);
		const tags = await api.fetchTags(batch);

		for (const tag of tags) {
			types.set(tag.name, tag.type);
			context.kv.set(api.site.origin + ":tag-type:" + tag.name, tag.type);
		}
	}

	return types;
}

export function namespacedTags(post: Post, types: ReadonlyMap<string, number>): string[] {
	return post.tags.map(
		(name) => {
			const type = types.get(name);
			const namespace = type === undefined ? undefined : namespaces[type];

			return namespace === undefined ? name : `${namespace}:${name}`;
		}
	);
}

export function creatorNames(post: Post, types: ReadonlyMap<string, number>): string[] {
	return post.tags.filter(name => types.get(name) === 1);
}
