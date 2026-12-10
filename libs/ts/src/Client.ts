import {DownloadSessions} from './DownloadSessions.js';
import {IDHANEventStream} from './EventStream.js';
import {Logger} from './Logger.js';
import {Subscriptions} from './Subscriptions.js';
import type {ClientOptions, VersionResponse} from './types.js';

export class IDHANClient {
	public readonly host: string;
	public api_key?: string;
	public event_stream: IDHANEventStream;
	public log: Logger;
	public subscriptions: Subscriptions;
	public sessions: DownloadSessions;

	constructor(options: ClientOptions) {
		this.host = options.host.replace(/\/+$/, '');
		this.api_key = options.api_key;
		this.event_stream = new IDHANEventStream(this);
		this.log = new Logger(this);
		this.subscriptions = new Subscriptions(this);
		this.sessions = new DownloadSessions(this);
	}

	public async version(): Promise<VersionResponse> {
		return this.request<VersionResponse>("/version");
	}

	private async request<T>(path: string, options: RequestInit = {}): Promise<T> {
		const headers = new Headers(options.headers);

		headers.set("Accept", "application/json");

		if (this.api_key)
			headers.set("Authorization", `${this.api_key}`);

		const response = await fetch(this.host + path, {
			...options, headers
		});

		if (!response.ok)
			throw new Error(`Request failed ${response.status}: ${response.statusText}`);

		return await response.json() as T;
	}
}
