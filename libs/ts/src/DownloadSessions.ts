import type {IDHANClient} from './Client.js';
import type {IDHANEvent} from './events.js';
import {deletedIds, type Keyed} from './state.js';

export interface DownloadSessionSummary {
	id: number;
	name: string;
	is_subscription: boolean;
	active: boolean;
}

export type SessionItemStatus = "pending" | "active" | "completed" | "failed_error" | "canceled" | "skipped";

export interface SessionItemRecord {
	imported_time: number | null;
	existing: boolean | null;
}

export interface SessionItemState {
	id: number;
	parent_id: number | null;
	status: SessionItemStatus;
	created_at: number;
	finished_at: number | null;
	error_message: string | null;
	url: string | null;
	generator_invocation: Record<string, unknown> | null;
	records: Keyed<SessionItemRecord>;
}

export interface DownloadSessionState extends DownloadSessionSummary {
	pending: number;
	running: number;
	completed: number;
	failed: number;
	canceled: number;
	skipped: number;
	items: Keyed<SessionItemState>;
}

export interface DownloadSessionsEvent extends IDHANEvent {
	type: "download_sessions";
	sessions: Keyed<DownloadSessionSummary>;
}

export interface DownloadSessionEvent extends IDHANEvent {
	type: "download_session";
	sessions: Keyed<DownloadSessionState>;
}

const notify_delay_ms = 16;

export class DownloadSessions {
	public version = 0;
	public session_list?: Keyed<DownloadSessionSummary>;
	private readonly client: IDHANClient;
	private listeners = new Set<() => void>();
	private notify_timer?: ReturnType<typeof setTimeout>;
	private watching_list = false;
	private readonly watched_sessions = new Set<number>();
	private sessions: Keyed<DownloadSessionState> = {};

	constructor(client: IDHANClient) {
		this.client = client;

		const events = client.event_stream.events;
		events.on("download_sessions", state => {
			this.session_list = state.sessions;
			this.changed();
		});
		events.on("download_session", state => {
			this.sessions = state.sessions;
			this.changed();
		});
		events.onPartial("download_session", () => {
		}, changes => {
			for (const id of deletedIds(changes.remove?.sessions, changes.sessions))
				this.watched_sessions.delete(id);
		});
		events.on("auth", auth => {
			if (auth.authed)
				this.resubscribe();
		});
		events.on("resync", () => this.resubscribe());
	}

	public session(id: number): DownloadSessionState | undefined {
		return this.watched_sessions.has(id) ? this.sessions[id] : undefined;
	}

	public isWatchingList(): boolean {
		return this.watching_list;
	}

	public isWatchingSession(id: number): boolean {
		return this.watched_sessions.has(id);
	}

	public async watchList(watch: boolean) {
		this.watching_list = watch;
		if (!watch)
			this.session_list = undefined;
		this.changed();

		const type = watch ? "subscribe_download_sessions" : "unsubscribe_download_sessions";
		await this.client.event_stream.sendExpectResponse({type});
	}

	public async watchSession(id: number, watch: boolean) {
		if (watch)
			this.watched_sessions.add(id);
		else
			this.watched_sessions.delete(id);
		this.changed();

		const type = watch ? "subscribe_download_session" : "unsubscribe_download_session";
		await this.client.event_stream.sendExpectResponse({type, session_id: id});
	}

	public onChange(listener: () => void): () => void {
		this.listeners.add(listener);
		return () => {
			this.listeners.delete(listener);
		};
	}

	private resubscribe() {
		const stream = this.client.event_stream;
		const requests: object[] = [];

		if (this.watching_list)
			requests.push({type: "subscribe_download_sessions"});
		for (const id of this.watched_sessions)
			requests.push({type: "subscribe_download_session", session_id: id});

		for (const request of requests)
			stream.sendExpectResponse(request).catch(error => console.error("Could not resubscribe", request, error));
	}

	private changed() {
		if (this.notify_timer !== undefined)
			return;

		this.notify_timer = setTimeout(() => {
			this.notify_timer = undefined;
			++this.version;
			for (const listener of this.listeners)
				listener();
		}, notify_delay_ms);
	}
}
