import type {File} from "megajs/dist/main.browser-es.mjs";
import type {Session} from "../packages/sdk/session.js";

export type ChunkRange = readonly [first: number, last: number];

const CHUNK_ATTEMPTS = 5;

class MegaBandwidthLimit extends Error {
	constructor(secondsLeft: string | null) {
		super(`Bandwidth limit reached: ${secondsLeft ?? 'unknown'} seconds until it resets`);
	}
}

async function fetchChunkOnce(file: File, location: string, [first, last]: ChunkRange): Promise<Uint8Array> {
	const response = await file.api.fetch(`${location}/${first}-${last}`);
	if (response.status !== 200) {
		await response.body?.cancel();
		if (response.status === 509) throw new MegaBandwidthLimit(response.headers.get('x-mega-time-left'));
		throw new Error(`MEGA returned HTTP ${response.status} for bytes ${first}-${last}`);
	}

	const bytes = new Uint8Array(await response.arrayBuffer());
	const expected = last - first + 1;
	if (bytes.length !== expected) throw new Error(`MEGA returned ${bytes.length} bytes for a ${expected} byte range`);

	return bytes;
}

export async function fetchChunk(file: File, location: string, range: ChunkRange, session: Session): Promise<Uint8Array> {
	for (let attempt = 1; ; ++attempt) {
		try {
			return await fetchChunkOnce(file, location, range);
		} catch (error) {
			if (error instanceof MegaBandwidthLimit || attempt >= CHUNK_ATTEMPTS) throw error;

			console.log(`Retrying a chunk of "${file.name}" after attempt ${attempt}:`, error);
			await session.delay(1000 * 2 ** attempt);
		}
	}
}
