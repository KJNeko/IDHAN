import type {IDHANClient} from './Client.js';
import {EventStore} from './EventStore.js';
import type {StateEvent, SubscriptionGroupCounts, SubscriptionGroupSettings} from './events.js';
import type {Keyed} from './state.js';

export const group_list_events = ["group_created", "group_updated", "group_removed", "group_counts"] as const;

export const group_detail_events = ["subscription_state", "subscription_removed"] as const;

export const group_count_events = ["group_counts", "group_removed"] as const;

const group_events = [...group_list_events, ...group_detail_events];

export const subscription_run_events = ["subscription_started", "subscription_finished"] as const;

export type SubscriptionEventName =
	typeof group_list_events[number]
	| typeof group_detail_events[number]
	| typeof subscription_run_events[number];

export interface SubscriptionState {
	id: number;
	parameters: Record<string, string | number>;
	enabled: boolean;
	dead: boolean;
	active: boolean;
	pending: boolean;
	session_id: number | null;
	last_finished_at: number | null;
	last_error: string | null;
	/** Estimated seconds between posts, if enough dated posts were observed. */
	seconds_per_post: number | null;
	rate_post_count: number | null;
	rate_window_seconds: number | null;
	/** Files newly imported in the last run, if a count was recorded. */
	last_imported_count: number | null;
	/** The newest post seen, in unix seconds; a subscription dies when this is too long ago. */
	latest_post_at: number | null;
	/** Distinct records the subscription has linked. */
	record_count: number;
	record_size_bytes?: bigint;
	/** When the scheduler next runs it, in unix seconds. */
	next_run_at: number;
}

export interface SubscriptionGroupState {
	id: number;
	settings?: SubscriptionGroupSettings;
	counts?: SubscriptionGroupCounts;
	subscriptions: Keyed<SubscriptionState>;
}

export class Subscriptions extends EventStore<SubscriptionEventName> {
	public groups: Keyed<SubscriptionGroupState> = {};

	constructor(client: IDHANClient) {
		super(client, [...group_list_events, ...group_detail_events, ...subscription_run_events], "group_id");
	}

	public isWatchingGroupList(): boolean {
		return this.watching(group_list_events, undefined, "list");
	}

	public async watchGroupList(watch: boolean) {
		await this.setWatching(group_list_events, undefined, "list", watch);
	}

	public isWatchingCounts(): boolean {
		return this.watching(group_count_events, undefined, "counts");
	}

	public async watchCounts(watch: boolean) {
		await this.setWatching(group_count_events, undefined, "counts", watch);
	}

	public isWatchingGroup(id: number | undefined): boolean {
		return this.watching(group_events, id, "group");
	}

	/** Watches settings, counts and subscriptions for one group or all groups when the ID is undefined. */
	public async watchGroup(id: number | undefined, watch: boolean) {
		await this.setWatching(group_events, id, "group", watch);
	}

	protected clear() {
		this.groups = {};
	}

	protected apply(event: StateEvent) {
		switch (event.type) {
			case "group_created":
			case "group_updated":
				this.entry(event.group_id).settings = event.settings;
				break;
			case "group_removed":
				delete this.groups[event.group_id];
				this.forget(event.group_id);
				break;
			case "group_counts":
				this.entry(event.group_id).counts = event.counts;
				break;
			case "subscription_state":
				this.entry(event.group_id).subscriptions[event.subscription_id] = {
					id: event.subscription_id,
					parameters: event.parameters,
					enabled: event.enabled,
					dead: event.dead,
					active: event.active,
					pending: event.pending,
					session_id: event.session_id,
					last_finished_at: event.last_finished_at,
					last_error: event.last_error,
					seconds_per_post: event.seconds_per_post ?? null,
					rate_post_count: event.rate_post_count ?? null,
					rate_window_seconds: event.rate_window_seconds ?? null,
					last_imported_count: event.last_imported_count ?? null,
					latest_post_at: event.latest_post_at ?? null,
					record_count: event.record_count,
					record_size_bytes: event.record_size_bytes == null ? undefined : BigInt(event.record_size_bytes),
					next_run_at: event.next_run_at
				};
				break;
			case "subscription_removed":
				delete this.entry(event.group_id).subscriptions[event.subscription_id];
				break;
		}
	}

	private entry(id: number): SubscriptionGroupState {
		const existing = this.groups[id];
		if (existing !== undefined)
			return existing;

		const created: SubscriptionGroupState = {id, subscriptions: {}};
		this.groups[id] = created;
		return created;
	}
}
