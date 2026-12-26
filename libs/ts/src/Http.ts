import {parseIntegers, type IntegerFields} from './internal/integers.js';
import type {ApiVersion} from './internal/apiVersion.js';
import type {VersionResponse} from './types.js';

export class IDHANApiError extends Error {
	constructor(public readonly status: number, message: string) {
		super(message);
		this.name = 'IDHANApiError';
	}
}

export function query(values: object): string {
	const params = new URLSearchParams();
	for (const [key, value] of Object.entries(values)) {
		if (value === undefined)
			continue;

		for (const item of Array.isArray(value) ? value : [value])
			params.append(key, String(item));
	}
	const encoded = params.toString();
	return encoded ? '?' + encoded : '';
}

export function jsonBody(value: unknown, signal?: AbortSignal): RequestInit {
	return {
		method: 'POST',
		headers: {'Content-Type': 'application/json'},
		body: JSON.stringify(value),
		signal
	};
}

export class Http {
	#apiVersion?: ApiVersion;
	#pendingVersion?: Promise<VersionResponse>;

	constructor(private readonly client: { host: string, api_key?: string }) {
	}

	/** Explicit version requests refresh the cached API number and share any in-flight lookup. */
	public version(): Promise<VersionResponse> {
		this.#pendingVersion ??= this.json<VersionResponse>('/version').then(response => {
			const {major, minor, patch} = response.idhan_api_version;
			const version: ApiVersion = [major, minor, patch];
			if (!version.every(part => Number.isSafeInteger(part) && part >= 0))
				throw new Error('Invalid IDHAN API version');

			this.#apiVersion = version;
			return response;
		}).finally(() => {
			this.#pendingVersion = undefined;
		});
		return this.#pendingVersion;
	}

	public async apiVersion(): Promise<ApiVersion> {
		if (!this.#apiVersion || this.#pendingVersion)
			await this.version();

		return this.#apiVersion!;
	}

	public source(path: string) {
		const headers: Record<string, string> = {};
		if (this.client.api_key)
			headers.Authorization = this.client.api_key;
		return {uri: this.client.host + path, headers};
	}

	public async response(path: string, options: RequestInit = {}): Promise<Response> {
		const headers = new Headers(options.headers);
		const source = this.source(path);
		for (const [name, value] of Object.entries(source.headers))
			headers.set(name, value);

		const response = await fetch(source.uri, {...options, headers});
		if (response.ok)
			return response;

		const body = await response.json().catch(() => undefined);
		const message = typeof body?.error === 'string' ? body.error : response.statusText;
		throw new IDHANApiError(response.status, `Request failed ${response.status}: ${message}`);
	}

	public async json<T>(
		path: string, options: RequestInit = {}, integers?: IntegerFields
	): Promise<T> {
		const headers = new Headers(options.headers);
		headers.set('Accept', 'application/json');
		const response = await this.response(path, {...options, headers});
		return integers ? parseIntegers<T>(await response.text(), integers) : response.json();
	}

	// Some successful mutations return {}, others have an empty body.
	public async update(path: string, value: unknown): Promise<void> {
		const response = await this.response(path, jsonBody(value));
		await response.text();
	}
}
