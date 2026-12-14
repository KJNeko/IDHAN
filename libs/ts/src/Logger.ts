import type {IDHANClient} from './Client.js';
import type {AuthEvent, IDHANEvent} from './events.js';

export type LogLevel = "trace" | "debug" | "info" | "warning" | "error" | "critical";

export interface LogEntry {
	/** Unix microseconds as decimal digits. */
	time: string;
	level: LogLevel;
	thread: string;
	message: string;
}

export interface IDHANLogEvent extends IDHANEvent, LogEntry {
	type: "log";
}

export type LogListener = (entry: LogEntry) => void;

export class Logger {
	private readonly client: IDHANClient;
	private listeners = new Set<LogListener>();
	private level?: LogLevel;

	constructor(client: IDHANClient) {
		this.client = client;

		const events = client.event_stream.events;
		events.on("log", event => this.receive(event));
		events.on("auth", event => this.onAuth(event));
		events.on("resync", () => this.backfill());
	}

	public subscribe(level: LogLevel = "info") {
		this.level = level;
		if (!this.client.event_stream.deferWatch()) this.client.event_stream.send({type: "subscribe_logs", level});
	}

	public unsubscribe() {
		this.level = undefined;
		if (!this.client.event_stream.deferWatch()) this.client.event_stream.send({type: "unsubscribe_logs"});
	}

	public onLog(listener: LogListener): () => void {
		this.listeners.add(listener);
		return () => {
			this.listeners.delete(listener);
		};
	}

	private receive(entry: LogEntry) {
		for (const listener of this.listeners)
			listener(entry);
	}

	private onAuth(auth: AuthEvent) {
		const lost_subs = auth.authed && !auth.resumed && this.level != undefined;
		if (lost_subs)
			this.subscribe(this.level);
	}

	private async backfill() {
		//TODO: Recover from `/log`
	}
}
