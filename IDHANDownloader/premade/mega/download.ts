import type {File} from "megajs/dist/main.browser-es.mjs";
import type {ImportWritable, Session} from "../packages/sdk/session.js";
import {createFile} from "../packages/sdk/file-import.js";
import {locateDownload, type DownloadLocation, type SessionAPI} from "./api.js";
import {fetchChunk, type ChunkRange} from "./chunk.js";
import {MegaDecryption} from "./decryption.js";

export interface ImportContext {
	session: Session;
	api: SessionAPI;
	failures: unknown[];
	connections: number;
	maxChunkSize: number;
}

const FIRST_CHUNK_SIZE = 128 * 1024;
const CHUNK_SIZE_STEP = 128 * 1024;

function* chunkRanges(size: number, maxChunkSize: number): Generator<ChunkRange> {
	let chunkSize = Math.min(FIRST_CHUNK_SIZE, maxChunkSize);
	let offset = 0;
	while (offset < size) {
		const last = Math.min(size, offset + chunkSize) - 1;
		yield [offset, last];
		offset = last + 1;
		chunkSize = Math.min(chunkSize + CHUNK_SIZE_STEP, maxChunkSize);
	}
}

function startChunk(file: File, location: DownloadLocation, range: ChunkRange, session: Session): Promise<Uint8Array> {
	const chunk = fetchChunk(file, location.url, range, session);
	// Handle early rejection until the writer awaits this chunk.
	chunk.catch(() => undefined);
	return chunk;
}

async function downloadChunks(
	file: File,
	location: DownloadLocation,
	context: ImportContext,
	decryption: MegaDecryption,
	writer: ImportWritable
): Promise<void> {
	const ranges = chunkRanges(location.size, context.maxChunkSize);
	const window: Promise<Uint8Array>[] = [];
	while (window.length < context.connections) {
		const next = ranges.next();
		if (next.done) break;
		window.push(startChunk(file, location, next.value, context.session));
	}

	try {
		while (window.length > 0) {
			const ciphertext = await window.shift()!;
			const next = ranges.next();
			if (!next.done) window.push(startChunk(file, location, next.value, context.session));

			const plaintext = await decryption.decrypt(ciphertext);
			const writeSize = 1024 * 1024;
			for (let offset = 0; offset < plaintext.length; offset += writeSize)
				await writer.write(plaintext.subarray(offset, offset + writeSize));
		}
	} finally {
		// Keep the session alive until outstanding requests settle.
		await Promise.allSettled(window);
	}
}

export async function importFile(file: File, source: URL, path: string, context: ImportContext): Promise<void> {
	if (!file.name) throw new Error('MEGA file has no decrypted filename; check the share key');
	if (!file.key) throw new Error('MEGA file has no decryption key');
	const decryption = await MegaDecryption.create(file.key);
	// MEGAJS assigns its global API to folder children.
	file.api = context.api;
	const location = await locateDownload(file);
	console.log(`Downloading "${path}" (${location.size} bytes)`);
	const staged = await createFile();
	const writer = staged.writable;
	try {
		await downloadChunks(file, location, context, decryption, writer);
		await decryption.verify();
	} catch (error) {
		await writer.abort().catch(() => undefined);
		throw error;
	}

	// A transfer or verification failure stops the tree. Independent storage failures are reported together.
	try {
		await context.session.import(staged, {
			filename: file.name,
			postUrl: source,
			tags: {}
		});
	} catch (error) {
		await writer.abort().catch(() => undefined);
		context.failures.push(error);
	}
}
