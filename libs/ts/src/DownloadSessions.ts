import type {IDHANClient} from './Client.js';
import {EventStore} from './EventStore.js';
import type {SessionCounts, SessionItemRecord, SessionItemStatus, StateEvent} from './events.js';
import type {Keyed} from './state.js';

export const session_list_events = [
	"session_created",
	"session_renamed",
	"session_removed",
	"session_state",
	"session_counts"
] as const;

export const session_item_events = ["item_added", "item_status", "item_records"] as const;

export const session_count_events = ["session_counts", "session_removed"] as const;

export type DownloadSessionEventName = typeof session_list_events[number] | typeof session_item_events[number];

export interface SessionItem {
	id: number;
	parent_id?: number | null;
	created_at?: number;
	url?: string | null;
	generator_invocation?: Record<string, unknown> | null;
	status?: SessionItemStatus;
	finished_at?: number | null;
	error_message?: string | null;
	records?: Keyed<SessionItemRecord>;
}

export interface DownloadSessionState {
	id: number;
	name?: string;
	is_subscription?: boolean;
	active?: boolean;
	counts?: SessionCounts;
	items: Keyed<SessionItem>;
}

export class DownloadSessions extends EventStore<DownloadSessionEventName> {
	public sessions: Keyed<DownloadSessionState> = {};

	constructor(client: IDHANClient) {
		super(client, [...session_list_events, ...session_item_events], "session_id");
	}

	public isWatchingList(): boolean {
		return this.watching(session_list_events, undefined, "list");
	}

	public async watchList(watch: boolean) {
		await this.setWatching(session_list_events, undefined, "list", watch);
	}

	public isWatchingCounts(): boolean {
		return this.watching(session_count_events, undefined, "counts");
	}

	public async watchCounts(watch: boolean) {
		await this.setWatching(session_count_events, undefined, "counts", watch);
	}

	public isWatchingItems(id?: number): boolean {
		return this.watching(session_item_events, id, "items");
	}

	public async watchItems(id: number | undefined, watch: boolean) {
		await this.setWatching(session_item_events, id, "items", watch);
	}

	protected clear() {
		this.sessions = {};
	}

	protected apply(event: StateEvent) {
		switch (event.type) {
			case "session_created": {
				const session = this.entry(event.session_id);
				session.name = event.name;
				session.is_subscription = event.is_subscription;
				break;
			}
			case "session_renamed":
				this.entry(event.session_id).name = event.name;
				break;
			case "session_removed":
				delete this.sessions[event.session_id];
				this.forget(event.session_id);
				break;
			case "session_state":
				this.entry(event.session_id).active = event.active;
				break;
			case "session_counts":
				this.entry(event.session_id).counts = event.counts;
				break;
			case "item_added": {
				const item = this.item(event.session_id, event.item_id);
				item.parent_id = event.parent_id;
				item.created_at = event.created_at;
				item.url = event.url;
				item.generator_invocation = event.generator_invocation;
				break;
			}
			case "item_status": {
				const item = this.item(event.session_id, event.item_id);
				item.status = event.status;
				item.finished_at = event.finished_at;
				item.error_message = event.error_message;
				break;
			}
			case "item_records":
				this.item(event.session_id, event.item_id).records = event.records;
				break;
		}
	}

	private entry(id: number): DownloadSessionState {
		const existing = this.sessions[id];
		if (existing !== undefined)
			return existing;

		const created: DownloadSessionState = {id, items: {}};
		this.sessions[id] = created;
		return created;
	}

	private item(session_id: number, id: number): SessionItem {
		const items = this.entry(session_id).items;
		const existing = items[id];
		if (existing !== undefined)
			return existing;

		const created: SessionItem = {id};
		items[id] = created;
		return created;
	}
}
