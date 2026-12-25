import './platform.js';

import {API, File, type APICallback} from 'megajs/dist/main.browser-es.mjs';
import {MegaDecryption} from './decryption.js';

import {applyOptions, generator, option, parser} from '../packages/sdk/decorators.js';
import type {GeneratorInput, ParserMetadata} from '../packages/sdk/parser.js';
import {createFile} from '../packages/sdk/file-import.js';
import type {DomainContext, ImportWritable, Session} from '../packages/sdk/session.js';
import type {BoundURLClass, ParameterDefinitions, ParameterValues} from '../packages/sdk/url-class.js';

const parameters = {
	shared: {}
} as const satisfies Record<string, ParameterDefinitions>;

export const urlClasses = [
	{
		id: 'mega',
		version: 1,
		parser: 'mega',
		hosts: [
			'mega.nz',
			'mega.co.nz',
			{
				host: '*.userstorage.mega.co.nz',
				requestRate: {concurrency: 4}
			}
		],
		requestRate: false,
		url_patterns: [{
			name: 'Shared file or folder',
			generator: 'shared',
			patterns:
				[{pathname: '/file/:id', hash: '*'}, {pathname: '/folder/:id', hash: '*'}, {pathname: '/', hash: '*'}]
		}]
	}
] as const satisfies readonly BoundURLClass<typeof parameters>[];

interface ImportContext {
	session: Session;
	api: SessionAPI;
	failures: unknown[];
	connections: number;
	maxChunkSize: number;
}

interface DownloadLocation {
	url: string;
	size: number;
}

type ChunkRange = readonly [first: number, last: number];

const FIRST_CHUNK_SIZE = 128 * 1024;
const CHUNK_SIZE_STEP = 128 * 1024;
const CHUNK_ATTEMPTS = 5;

/** MEGAJS's global API and retry timers retain the realm of the first invocation. */
class SessionAPI extends API {
	constructor(private readonly session: Session) {
		super(false, {fetch: (input, init) => fetch(input, init)});
	}

	override request(command: Record<string, unknown>, callback?: APICallback): Promise<unknown> {
		const result = this.requestWithRetry(command);
		if (callback === undefined) return result;

		return result.then(
			response => {
				callback(null, response);
				return response;
			},
			error => {
				callback(error instanceof Error ? error : new Error(String(error)));
			}
		);
	}

	private async requestWithRetry(command: Record<string, unknown>): Promise<unknown> {
		const request = {...command};
		for (let attempt = 1; ; ++attempt) {
			const retry: Record<string, unknown> = {...request, _querystring: command._querystring};
			try {
				// Disable library timers; delays must belong to the session making this request.
				return await super.request(retry, undefined, 4);
			} catch (error) {
				if (!(error instanceof Error) || !error.message.startsWith('EAGAIN (-3)') || attempt >= 5) throw error;

				// MEGAJS leaves a computed hashcash token on the command when a challenge needs a retry.
				if (typeof retry._hashcash === 'string') request._hashcash = retry._hashcash;
				await this.session.delay(1000 * 2 ** attempt);
			}
		}
	}
}

class MegaBandwidthLimit extends Error {
	constructor(secondsLeft: string | null) {
		super(`Bandwidth limit reached: ${secondsLeft ?? 'unknown'} seconds until it resets`);
	}
}

async function locateDownload(file: File): Promise<DownloadLocation> {
	const command: Record<string, unknown> = {a: 'g', g: 1, ssl: 2};
	if (file.nodeId) {
		command.n = file.nodeId;
	} else if (Array.isArray(file.downloadId)) {
		command._querystring = {n: file.downloadId[0]};
		command.n = file.downloadId[1];
	} else {
		command.p = file.downloadId;
	}

	const response = await file.api.request(command) as { g?: unknown; s?: unknown };
	if (typeof response.g !== 'string' || !response.g.startsWith('http'))
		throw new Error('MEGA servers returned an invalid download location, maybe caused by rate limit');

	if (typeof response.s !== 'number') throw new Error('MEGA servers returned no file size');
	if (!Number.isSafeInteger(response.s) || response.s < 0) throw new Error('MEGA servers returned an invalid file size');

	return {url: response.g, size: response.s};
}

// Chunks grow by 128 KiB from 128 KiB up to maxChunkSize, as MEGAJS sizes them, so the first bytes arrive quickly.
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

async function fetchChunkOnce(file: File, location: DownloadLocation, [first, last]: ChunkRange): Promise<Uint8Array> {
	const response = await file.api.fetch(`${location.url}/${first}-${last}`);
	if (response.status === 509) throw new MegaBandwidthLimit(response.headers.get('x-mega-time-left'));

	if (response.status !== 200) throw new Error(`MEGA returned HTTP ${response.status} for bytes ${first}-${last}`);

	const bytes = new Uint8Array(await response.arrayBuffer());
	const expected = last - first + 1;
	if (bytes.length !== expected) throw new Error(`MEGA returned ${bytes.length} bytes for a ${expected} byte range`);

	return bytes;
}

async function fetchChunk(file: File, location: DownloadLocation, range: ChunkRange, session: Session): Promise<Uint8Array> {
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

function startChunk(file: File, location: DownloadLocation, range: ChunkRange, session: Session): Promise<Uint8Array> {
	const chunk = fetchChunk(file, location, range, session);
	// A failure surfaces when the chunk's turn to be written comes; until then it is not unhandled.
	chunk.catch(() => undefined);
	return chunk;
}

/**
 * Keeps up to `connections` chunks fetching or waiting to be written. Writing a chunk starts the next one,
 * so every slot is refilled no matter what order the chunks finish in.
 */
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

	while (window.length > 0) {
		const ciphertext = await window.shift()!;
		const next = ranges.next();
		if (!next.done) window.push(startChunk(file, location, next.value, context.session));

		const plaintext = await decryption.decrypt(ciphertext);
		const writeSize = 1024 * 1024;
		for (let offset = 0; offset < plaintext.length; offset += writeSize)
			await writer.write(plaintext.subarray(offset, offset + writeSize));
	}
}

async function importFile(file: File, source: URL, path: string, context: ImportContext): Promise<void> {
	if (!file.name) throw new Error('MEGA file has no decrypted filename; check the share key');
	if (!file.key) throw new Error('MEGA file has no decryption key');
	const decryption = await MegaDecryption.create(file.key);
	// MEGAJS creates folder children with its global API, including directly selected children.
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

async function importTree(file: File, source: URL, path: string, context: ImportContext): Promise<void> {
	if (!file.directory) {
		await importFile(file, source, path, context);
		return;
	}
	for (const child of file.children ?? []) {
		const childPath = path ? `${path}/${child.name ?? ''}` : child.name ?? '';
		const nodeId = child.nodeId ?? (Array.isArray(child.downloadId) ? child.downloadId[1] : undefined);
		if (!nodeId) throw new Error('MEGA folder entry has no node ID');
		const childUrl = new URL(source);
		childUrl.hash = `${childUrl.hash.slice(1).split('/file/')[0]}/file/${nodeId}`;
		await importTree(child, childUrl, childPath, context);
	}
}

@parser({id: 'mega', version: 1})
export default class Mega {
	declare static readonly metadata: ParserMetadata;

	@option({
		type: 'number',
		default: 10,
		minimum: 1,
		integer: true,
		description: 'Chunks fetched or waiting to be written per file. IDHAN also limits host concurrency.'
	})
	accessor maxConnections = 10;

	@option({
		type: 'number',
		default: 1024 * 1024 * 4,
		minimum: 1,
		integer: true,
		description: 'Maximum download chunk size in bytes.'
	})
	accessor maxChunkSize = 1024 * 1024 * 4;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator('shared', parameters.shared, {urlOnly: true})
	async shared(input: GeneratorInput<ParameterValues<typeof parameters.shared>>, session: Session): Promise<void> {
		if (!input.url) throw new Error('A MEGA share URL including its decryption key is required');
		const url = new URL(input.url);
		const api = new SessionAPI(session);
		const file = File.fromURL(url.href, {api});
		// Folder links selecting a child return that child rather than mutating the root object.
		const loaded = await file.loadAttributes();
		console.log(`Opened shared ${loaded.directory ? 'folder' : 'file'} "${loaded.name ?? ''}"`);
		const source = file.directory && loaded === file ? new URL(await file.link({})) : url;
		const failures: unknown[] = [];
		await importTree(loaded, source, loaded.name ?? '', {
			session,
			api,
			failures,
			connections: this.maxConnections,
			maxChunkSize: this.maxChunkSize
		});

		if (failures.length === 1) throw failures[0];
		if (failures.length > 1)
			throw new AggregateError(failures, `MEGA imports failed (${failures.length}): ${String(failures[0])}`);
	}
}
