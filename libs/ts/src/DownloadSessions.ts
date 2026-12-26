import {randomUuid} from './uuid.js';
import type {IDHANClient} from './Client.js';
import {EventStore} from './EventStore.js';
import type {
	SessionCounts,
	SessionItemRecord,
	SessionItemStatus,
	StateEvent,
	SubscriptionProgressEvent
} from './events.js';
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

const live_events = ["subscription_progress", "subscription_records_added"] as const;
export type DownloadSessionEventName =
	typeof session_list_events[number] | typeof session_item_events[number] | typeof live_events[number];

export interface SessionItem {
	id: number;
	parent_id?: number | null;
	created_at?: number;
	url?: string | null;
	generator_invocation?: Record<string, unknown> | null;
	status?: SessionItemStatus;
	finished_at?: number | null;
	error_message?: string | null;
	unavailable_reason?: string | null;
	error_silenced?: boolean;
	records?: Keyed<SessionItemRecord>;
}

export interface DownloadSessionState {
	id: number;
	name?: string;
	is_subscription?: boolean;
	active?: boolean;
	counts?: SessionCounts;
	progress?: SubscriptionProgressEvent;
	items: Keyed<SessionItem>;
}

export class DownloadSessions extends EventStore<DownloadSessionEventName> {
	private readonly readyRecords = new Set<number>();
	private readonly refreshRecords = new Map<number, Set<() => void>>();
	public sessions: Keyed<DownloadSessionState> = {};

	constructor(client: IDHANClient) {
		// Record deltas go directly to followers. They never invalidate the whole session store.
		super(client, [...session_list_events, ...session_item_events, "subscription_progress"], "session_id");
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

	public watchProgress(session: number, watch: boolean, holder = "progress") {
		return this.setWatching(["subscription_progress"], session, holder, watch);
	}

	/** Subscribe before reading the initial HTTP page. Buffer links during the read. */
	public followRecords(subscription: number, session: number, options: {
		limit?: number;
		onRecords: (ids: number[]) => void;
		onError: (error: unknown) => void;
	}): () => void {
		const holder = randomUuid();
		const events = ["subscription_records_added"] as const;
		let stopped = false;
		let request: AbortController | undefined;
		let ids: number[] = [];
		let loading = true;
		const prepend = (added: number[], previous: number[]) =>
			[...new Set([...added, ...previous])].slice(0, options.limit || undefined);

		const off = this.client.event_stream.events.on("subscription_records_added", event => {
			if (event.session_id !== session || event.subscription_id !== subscription) return;
			ids = prepend(event.record_ids, ids);
			if (!loading) options.onRecords(ids);
		});
		const refresh = () => {
			if (stopped) return;
			request?.abort();
			const controller = new AbortController();
			request = controller;
			loading = true;
			ids = [];
			this.client.subscriptionApi.records(subscription, {limit: options.limit}, controller.signal)
			.then(page => {
				if (controller.signal.aborted) return;
				loading = false;
				ids = prepend(ids, page);
				options.onRecords(ids);
			})
			.catch(error => {
				if (controller.signal.aborted) return;
				loading = false;
				options.onError(error);
				if (ids.length) options.onRecords(ids);
			});
		};
		const listeners = this.refreshRecords.get(session) ?? new Set<() => void>();
		this.refreshRecords.set(session, listeners);
		listeners.add(refresh);
		if (this.readyRecords.has(session)) refresh();
		this.subscribe(events, session, holder).catch(error => {
			// Older servers can still return a current page without streaming new links.
			if (!stopped) options.onError(error);
			refresh();
		});
		return () => {
			if (stopped) return;
			stopped = true;
			request?.abort();
			off();
			listeners.delete(refresh);
			if (listeners.size === 0) this.refreshRecords.delete(session);
			this.unsubscribe(events, session, holder).catch(() => {
			});
		};
	}

	protected subscribed(events: readonly DownloadSessionEventName[], id?: number) {
		if (id === undefined || !events.includes("subscription_records_added")) return;
		if (!this.hasTarget("subscription_records_added", id)) return;
		this.readyRecords.add(id);
		for (const refresh of this.refreshRecords.get(id) ?? []) refresh();
	}

	protected released(events: readonly DownloadSessionEventName[], id?: number) {
		if (id === undefined) return;
		if (events.includes("subscription_records_added")) this.readyRecords.delete(id);
		if (events.includes("subscription_progress") && this.sessions[id])
			delete this.sessions[id].progress;
	}

	protected clear() {
		this.readyRecords.clear();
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
				this.readyRecords.delete(event.session_id);
				delete this.sessions[event.session_id];
				this.forget(event.session_id);
				break;
			case "session_state":
				this.entry(event.session_id).active = event.active;
				break;
			case "subscription_progress":
				if (this.hasTarget(event.type, event.session_id) || this.hasTarget(event.type))
					this.entry(event.session_id).progress = event;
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
				item.unavailable_reason = event.unavailable_reason;
				item.error_silenced = event.error_silenced;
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
