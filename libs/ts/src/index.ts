import {v4 as uuidv4} from 'uuid'

export interface ClientOptions {
	host: string;
	api_key: string;
}

export interface VersionResponse {
	idhan_server_version: { string: string, major: number, minor: number, patch: number },
	idhan_api_version: { string: string, major: number, minor: number, patch: number },
	branch: string,
	commit: string,
	tag: string,
	build: string,
	unsynced: boolean,
	build_on: string
}

export interface IDHANEvent {
	type: string;
	uid?: string;
}

export interface AuthEvent extends IDHANEvent {
	type: "auth";
	authed: boolean;
	session_id?: string;
	resumed?: boolean;
}

interface PendingReqeust {
	resolve: (value: IDHANEvent) => void;
	reject: (reason?: any) => void;
}

export class IDHANEventStream {
	public auth?: Promise<AuthEvent>;
	public auth_info?: AuthEvent;
	public readonly ready: Promise<AuthEvent>;
	private resolveReady!: (auth: AuthEvent) => void;

	private socket: WebSocket;
	private pending = new Map<string, PendingReqeust>();
	private readonly client: IDHANClient;
	private retry_count = 0;

	constructor(client: IDHANClient) {
		this.client = client;
		this.ready = new Promise<AuthEvent>(resolve => {
			this.resolveReady = resolve;
		})
		this.socket = new WebSocket(new URL('/events', client.host));

		this.setupSocket();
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

		this.auth.then((auth_status) => {
			this.auth_info = auth_status;
			this.resolveReady(auth_status);
		});
	}

	private setupSocket() {

		this.socket.onopen = () => {
			console.log("Socket Opened");
			this.submitAuth();
		}

		this.socket.onmessage = (event) => {
			this.receiveMessage(event)
		};

		this.socket.onclose = async (event) => {
			// Were we authed?
			if (this.auth === undefined) {
				console.log("Socket closed before auth");
				return;
			}

			const auth_status = await this.auth;
			// Did the server accept our auth?
			if (!auth_status.authed) {
				console.log("Socket closed because auth failed");
				return;
			}

			this.socket = new WebSocket(new URL('/events', this.client.host));

			// Retry connection
			this.setupSocket();
			this.retry_count = this.retry_count + 1;

			if (this.retry_count > 3)
				return;
		}
	}

	private async receiveMessage(event: MessageEvent<any>) {
		// All events are JSON with a `type` field as well as a UID if the response is for a specific event

		const data: IDHANEvent = JSON.parse(event.data);

		if (data.uid !== undefined) {
			// route to the awaiting object
			const pending = this.pending.get(data.uid);

			if (pending !== undefined) {
				this.pending.delete(data.uid);
				pending.resolve(data);
				return;
			}
		}
	}

	private send<T>(data: T) {
		this.socket.send(JSON.stringify(data));
	}

	private sendExpectResponse<TResponse>(data: object): Promise<TResponse> {
		const uid = uuidv4();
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

}

export class SubscriptionList {

}

export class SessionList {


}

export class IDHANClient {
	public readonly host: URL;
	public api_key?: string;
	public subscriptions: SubscriptionList;
	public sessions: SessionList;
	public event_stream: IDHANEventStream;

	constructor(options: ClientOptions) {
		this.host = new URL(options.host);
		this.api_key = options.api_key;
		this.event_stream = new IDHANEventStream(this);
		this.subscriptions = new SubscriptionList();
		this.sessions = new SessionList();
	}

	public async version(): Promise<VersionResponse> {
		return this.request<VersionResponse>("/version");
	}

	private async request<T>(path: string, options: RequestInit = {}): Promise<T> {
		const headers = new Headers(options.headers);

		headers.set("Accept", "application/json");

		if (this.api_key)
			headers.set("Authorization", `${this.api_key}`);

		const response = await fetch(new URL(path, this.host), {
			...options, headers
		});

		if (!response.ok)
			throw new Error(`Request failed ${response.status}: ${response.statusText}`);

		return await response.json() as T;
	}


}






