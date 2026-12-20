import type {IDHANClient, RecordInfo} from '@idhan/client';

const batchSize = 512;
const concurrency = 4;
type GalleryRecord = Pick<RecordInfo, 'file' | 'media' | 'kind'> & { tags: string[] };

// One cache per search. Scrolling changes the next request, never the set of results.
export class GalleryMetadata {
	readonly records = new Map<number, GalleryRecord>();
	readonly counts = new Map<string, number>();
	readonly pending: Set<number>;
	missing = 0;

	constructor(ids: number[]) {
		this.pending = new Set(ids);
	}

	async load(
		client: Pick<IDHANClient, 'metadata'>,
		visible: () => number[],
		searchSignal: AbortSignal,
		update: () => void,
	) {
		const controller = new AbortController();
		const signal = AbortSignal.any([searchSignal, controller.signal]);

		// Keep outstanding IDs pending until success so progress and retries stay accurate.
		const inFlight = new Set<number>();
		const remaining = this.pending.values();
		const nextBatch = () => {
			const next = visible().filter(id => this.pending.has(id) && !inFlight.has(id)).slice(0, batchSize);
			if (next.length) return next;

			// Keep the first request small if layout hasn't measured the viewport yet.
			const limit = this.records.size || this.missing || inFlight.size ? batchSize : 64;
			while (next.length < limit) {
				const item = remaining.next();
				if (item.done) break;
				if (!inFlight.has(item.value)) next.push(item.value);
			}
			return next;
		};

		const worker = async () => {
			while (!signal.aborted) {
				const next = nextBatch();
				if (!next.length) return;
				for (const id of next) inFlight.add(id);

				const {records, missing} = await client.metadata(next, signal);
				if (signal.aborted) return;
				for (const {id, file, media, kind, tags} of records) {
					const names = new Set(tags.map((tag) => tag.text));
					for (const name of names) this.counts.set(name, (this.counts.get(name) ?? 0) + 1);
					this.records.set(id, {file, media, kind, tags: [...names]});
				}
				this.missing += missing.length;
				for (const id of next) {
					inFlight.delete(id);
					this.pending.delete(id);
				}
				update();
			}
		};

		try {
			await Promise.all(Array.from({length: concurrency}, worker));
		} catch (error) {
			// Stop sibling requests before a retry can reuse this cache.
			controller.abort();
			throw error;
		}
	}
}
