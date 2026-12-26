import {API, type File, type APICallback} from "megajs/dist/main.browser-es.mjs";
import type {Session} from "../packages/sdk/session.js";
import {parseHttpUrl} from "../packages/sdk/urls.js";

export interface DownloadLocation {
	url: string;
	size: number;
}

/** MEGAJS's global API and retry timers retain the realm of the first invocation. */
export class SessionAPI extends API {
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

export async function locateDownload(file: File): Promise<DownloadLocation> {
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
	const url = typeof response.g === 'string' ? parseHttpUrl(response.g) : null;
	if (!url)
		throw new Error('MEGA servers returned an invalid download location, maybe caused by rate limit');

	if (typeof response.s !== 'number') throw new Error('MEGA servers returned no file size');
	if (!Number.isSafeInteger(response.s) || response.s < 0) throw new Error('MEGA servers returned an invalid file size');

	return {url: url.href, size: response.s};
}
