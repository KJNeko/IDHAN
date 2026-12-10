import type {IDHANClient} from './Client.js';
import type {AuthEvent, IDHANErrorEvent, EventEmitter, IDHANEvent, IDHANEvents} from './events.js';
import {TypedEmitter} from './TypedEmitter.js';
import {randomUuid} from './uuid.js';
import type {DeepPartial} from './state.js';

const reconnect_delay_ms = 3000;

interface PendingRequest {
	resolve: (value: IDHANEvent) => void;
	reject: (reason?: any) => void;
}

export class IDHANEventStream {
	public readonly events: EventEmitter = new TypedEmitter();
	public auth?: Promise<AuthEvent>;
	public auth_info?: AuthEvent;
	public readonly ready: Promise<AuthEvent>;
	private resolveReady!: (auth: AuthEvent) => void;

	private socket!: WebSocket;
	private pending = new Map<string, PendingRequest>();
	private readonly client: IDHANClient;

	constructor(client: IDHANClient) {
		this.client = client;
		this.ready = new Promise<AuthEvent>(resolve => {
			this.resolveReady = resolve;
		})

		this.connect();
	}

	send<T>(data: T) {
		this.socket.send(JSON.stringify(data));
	}

	sendExpectResponse<TResponse>(data: object): Promise<TResponse> {
		const uid = randomUuid();
		return new Promise<TResponse>((resolve, reject) => {
			this.pending.set(uid, {resolve: (data) => resolve(data as TResponse), reject});
			try {
				this.send({...data, uid});
			} catch (error) {
				this.pending.delete(uid);
				reject(error);
			}
		});
	}

	private submitAuth() {
		if (this.auth_info === undefined) // First auth
			this.auth = this.sendExpectResponse<AuthEvent>({type: "auth", api_key: this.client.api_key});
		else
			this.auth = this.sendExpectResponse<AuthEvent>({
				type: "auth",
				api_key: this.client.api_key,
				session_id: this.auth_info?.session_id
			});

		this.auth.then(
			(auth_status) => {
				this.auth_info = auth_status;
				this.resolveReady(auth_status);
				this.events.emit('auth', auth_status);
			},
			() => {
				// The socket closed before the reply; handleClose retries
			});
	}

	private connect() {
		const events_url = this.client.host.replace(/^http/, 'ws') + '/events';
		this.socket = new WebSocket(events_url);

		this.socket.onopen = () => {
			console.log("Socket Opened");
			this.submitAuth();
		};

		this.socket.onmessage = (event) => {
			this.handleEvent(event);
		};

		this.socket.onclose = () => {
			this.handleClose();
		};
	}

	private handleClose() {
		for (const pending of this.pending.values())
			pending.reject(new Error("Socket closed before a reply arrived"));

		this.pending.clear();

		if (this.auth_info?.authed === false) {
			console.log("Socket closed because auth failed");
			return;
		}

		console.log(`Socket closed, reconnecting in ${reconnect_delay_ms / 1000}s`);
		setTimeout(() => this.connect(), reconnect_delay_ms);
	}

	private handleEvent(event: MessageEvent<string>) {
		// All events are JSON with a `type` field as well as a UID if the response is for a specific event

		const data = JSON.parse(event.data) as IDHANEvent;

		console.log("Received event", data);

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
			if (data.partial)
				this.events.emitPartial(type, data as DeepPartial<IDHANEvents[keyof IDHANEvents]>);
			else
				this.events.emit(type, data as IDHANEvents[keyof IDHANEvents]);
		}
	}

}
