import './platform.js';

import {File} from 'megajs/dist/main.browser-es.mjs';
import {SessionAPI} from "./api.js";
import {importFile, type ImportContext} from "./download.js";

import {applyOptions, generator, option, parser} from '../packages/sdk/decorators.js';
import type {GeneratorInput, ParserMetadata} from '../packages/sdk/parser.js';
import type {DomainContext, Session} from '../packages/sdk/session.js';
import {SharedParams} from "./routes.js";

export {urlClasses} from "./routes.js";

async function importTree(file: File, source: URL, path: string, context: ImportContext): Promise<void> {
	if (!file.directory) {
		await importFile(file, source, path, context);
		return;
	}
	for (const child of file.children ?? []) {
		const childName = child.name ?? '';
		const childPath = path ? `${path}/${childName}` : childName;

		let nodeId = child.nodeId;
		if (nodeId == null && Array.isArray(child.downloadId)) {
			nodeId = child.downloadId[1];
		}
		if (!nodeId) throw new Error('MEGA folder entry has no node ID');

		const childUrl = new URL(source);
		const folderKey = source.hash.slice(1).split('/file/')[0];
		childUrl.hash = `${folderKey}/file/${nodeId}`;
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
	accessor maxConnections!: number;

	@option({
		type: 'number',
		default: 1024 * 1024 * 4,
		minimum: 1,
		integer: true,
		description: 'Maximum download chunk size in bytes.'
	})
	accessor maxChunkSize!: number;

	constructor(site: DomainContext) {
		applyOptions(this, site.options);
	}

	@generator('shared', SharedParams, {urlOnly: true})
	async shared(input: GeneratorInput<SharedParams>, session: Session): Promise<void> {
		if (!input.url) throw new Error('A MEGA share URL including its decryption key is required');
		const url = new URL(input.url);
		const api = new SessionAPI(session);
		const file = File.fromURL(url.href, {api});
		const loaded = await file.loadAttributes();
		console.log(`Opened shared ${loaded.directory ? 'folder' : 'file'} "${loaded.name ?? ''}"`);

		let source = url;
		if (file.directory && loaded === file) {
			const folderLink = await file.link({});
			source = new URL(folderLink);
		}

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
