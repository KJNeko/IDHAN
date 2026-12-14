import {DownloadSessions} from './DownloadSessions.js';
import {IDHANEventStream} from './EventStream.js';
import {Logger} from './Logger.js';
import {Subscriptions} from './Subscriptions.js';
import type {ClientOptions, ImportHistoryOptions, ImportHistoryResponse, VersionResponse} from './types.js';
import {WorkerStats} from './WorkerStats.js';

export class IDHANClient {
	public readonly host: string;
	public api_key?: string;
	public event_stream: IDHANEventStream;
	public log: Logger;
	public subscriptions: Subscriptions;
	public sessions: DownloadSessions;
	public workers: WorkerStats;

	constructor(options: ClientOptions) {
		this.host = options.host.replace(/\/+$/, '');
		this.api_key = options.api_key;
		this.event_stream = new IDHANEventStream(this);
		this.log = new Logger(this);
		this.subscriptions = new Subscriptions(this);
		this.sessions = new DownloadSessions(this);
		this.workers = new WorkerStats(this);
	}

	public close() {
		this.event_stream.close();
	}

	public async version(): Promise<VersionResponse> {
		return this.request<VersionResponse>("/version");
	}

	public async importHistory(options: ImportHistoryOptions = {}): Promise<ImportHistoryResponse> {
		const utc_offset_minutes = options.utc_offset_minutes ?? -new Date().getTimezoneOffset();
		const parameters = new URLSearchParams({utc_offset_minutes: String(utc_offset_minutes)});

		if (options.from)
			parameters.set("from", options.from);

		if (options.to)
			parameters.set("to", options.to);

		return this.request<ImportHistoryResponse>(`/records/stats/imports?${parameters}`);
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
