import {parseIntegers} from './internal/integers.js';
import type {IDHANClient} from './Client.js';
import type {AuthEvent, IDHANErrorEvent, EventEmitter, IDHANEvent, IDHANEvents, SnapshotEvent} from './events.js';
import {TypedEmitter} from './TypedEmitter.js';
import {randomUuid} from './uuid.js';

/** An interrupted watch is restored on the next fresh connection. */
export class StreamInterrupted extends Error {
}

interface PendingRequest {
	resolve: (value: IDHANEvent) => void;
	reject: (reason?: any) => void;
}

export class IDHANEventStream {
	public readonly events: EventEmitter = new TypedEmitter();
	public auth_info?: AuthEvent;
	public readonly ready: Promise<AuthEvent>;
	/**
	 * Running totals since the stream was created, for measuring its traffic. `events` counts each
	 * event inside a snapshot; `chars` is the length of the messages' text, close to their size in bytes.
	 */
	public readonly received = {messages: 0, events: 0, chars: 0};
	private resolveReady!: (auth: AuthEvent) => void;

	private socket?: WebSocket;
	private paused = false;
	private authenticated = false;
	private failures = 0;
	private sequence = "0";
	private session?: string;
	private resuming = false;
	private pending = new Map<string, PendingRequest>();
	private readonly client: IDHANClient;
	private closed = false;
	private reconnect_timer?: ReturnType<typeof setTimeout>;

	constructor(client: IDHANClient) {
		this.client = client;
		this.ready = new Promise<AuthEvent>(resolve => {
			this.resolveReady = resolve;
		})

		this.connect();
	}

	/** Stop traffic and retries. Keep desired watches, including changes made while paused. */
	pause() {
		if (this.closed || this.paused) return;
		this.paused = true;
		this.disconnect();
	}

	/** Start a fresh live session without replaying stale progress. */
	resume() {
		if (this.closed || !this.paused) return;
		this.paused = false;
		this.failures = 0;
		this.connect();
	}

	close() {
		this.closed = true;
		this.disconnect();
	}

	/** @internal Offline watch changes require a fresh session, not a replay of obsolete watches. */
	deferWatch(): boolean {
		if (this.closed) throw new Error("Event stream closed");
		if (this.authenticated) return false;
		this.session = undefined;
		if (this.resuming) {
			this.disconnect();
			this.connect();
		}
		return true;
	}

	send<T>(data: T) {
		if (!this.authenticated || !this.socket) throw new Error("Event stream offline");
		this.socket.send(JSON.stringify(data));
	}

	sendExpectResponse<TResponse>(data: object): Promise<TResponse> {
		return this.request(uid => this.send({...data, uid}));
	}

	private disconnect() {
		clearTimeout(this.reconnect_timer);
		const socket = this.socket;
		this.socket = undefined;
		this.session = undefined;
		this.authenticated = this.resuming = false;
		this.interrupt();
		socket?.close();
	}

	private interrupt() {
		for (const pending of this.pending.values())
			pending.reject(new StreamInterrupted("Socket closed before a reply arrived"));
		this.pending.clear();
	}

	private request<T>(send: (uid: string) => void): Promise<T> {
		const uid = randomUuid();
		return new Promise<T>((resolve, reject) => {
			this.pending.set(uid, {resolve: data => resolve(data as T), reject});
			try {
				send(uid);
			} catch (error) {
				this.pending.delete(uid);
				reject(error);
			}
		});
	}

	private async submitAuth(socket: WebSocket) {
		this.resuming = this.session !== undefined;
		let auth: AuthEvent;
		try {
			auth = await this.request<AuthEvent>(uid => {
				const json = JSON.stringify({
					type: "auth",
					uid,
					api_key: this.client.api_key,
					session_id: this.session
				});
				// The server expects a numeric uint64. Never round through a JS number.
				socket.send(this.resuming ? json.slice(0, -1) + ',"seq":' + this.sequence + '}' : json);
			});
		} catch {
			if (this.socket === socket) socket.close();
			return;
		}
		if (this.socket !== socket) return;
		this.resuming = false;
		this.auth_info = auth;
		this.authenticated = auth.authed;
		this.session = auth.session_id;
		if (!auth.resumed) this.sequence = "0";
		this.failures = 0;
		this.resolveReady(auth);
		this.events.emit("auth", auth);
	}

	private connect() {
		if (this.closed || this.paused || this.socket) return;
		const socket = new WebSocket(this.client.host.replace(/^http/, 'ws') + '/events');
		this.socket = socket;
		socket.onopen = () => {
			if (this.socket === socket) void this.submitAuth(socket);
		};
		socket.onmessage = event => {
			if (this.socket === socket) this.handleEvent(event);
		};
		socket.onclose = () => {
			if (this.socket !== socket) return;
			this.socket = undefined;
			// A lost watch acknowledgement makes the server's targets uncertain.
			// A failed handshake alone doesn't change them, so keep the replay cursor.
			if (this.authenticated && this.pending.size) this.session = undefined;
			this.authenticated = this.resuming = false;
			this.interrupt();
			if (this.auth_info?.authed === false) return;
			const delay = Math.min(30000, 3000 * 2 ** this.failures++);
			this.reconnect_timer = setTimeout(() => this.connect(), delay * (0.8 + Math.random() * 0.2));
		};
	}

	private handleEvent(event: MessageEvent<string>) {
		// All events are JSON with a `type` field as well as a UID if the response is for a specific event

		const data = parseIntegers<IDHANEvent>(event.data, {
			keys: ['seq', 'time', 'thread', 'record_size_bytes'],
			include: (parent, key) => {
				if (key === 'seq') return typeof parent.type === 'string';
				if (key === 'record_size_bytes') return parent.type === 'subscription_state';
				return parent.type === 'log';
			},
			format: 'string'
		});

		++this.received.messages;
		this.received.chars += event.data.length;
		this.received.events += data.type === "snapshot" ? (data as SnapshotEvent).events.length : 1;

		if (data.uid !== undefined) {
			// route to the awaiting object
			const pending = this.pending.get(data.uid);

			if (pending !== undefined) {
				this.pending.delete(data.uid);
				if (data.type === "error")
					pending.reject(new Error((data as IDHANErrorEvent).message));
				else
					pending.resolve(data);
				return;
			}
		} else {
			// general event, Does not go to a specific request
			const type = data.type as keyof IDHANEvents;
			this.events.emit(type, data as IDHANEvents[keyof IDHANEvents]);
			if (data.seq !== undefined && /^(0|[1-9][0-9]*)$/.test(data.seq))
				this.sequence = data.seq;
		}
	}

}
