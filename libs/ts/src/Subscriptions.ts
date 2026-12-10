import type {IDHANClient} from './Client.js';
import type {IDHANEvent} from './events.js';
import {deletedIds, type Keyed} from './state.js';

export interface SubscriptionGroupCounts {
	total: number;
	running: number;
	queued: number;
	failed: number;
	dead: number;
	disabled: number;
	last_finished_at: number | null;
}

export interface SubscriptionGroupSummary {
	id: number;
	name: string;
	generator: string;
	site_id: string | null;
	enabled: boolean;
}

export interface SubscriptionSummary {
	id: number;
	parameters: Record<string, string | number>;
	enabled: boolean;
	dead: boolean;
	active: boolean;
	pending: boolean;
	session_id: number | null;
	last_finished_at: number | null;
	last_error: string | null;
}

export interface SubscriptionGroupState extends SubscriptionGroupSummary {
	interval_seconds: number;
	target_files_per_check: number;
	max_running: number;
	idle_seconds: number;
	idle_until: number | null;
	subscriptions: Keyed<SubscriptionSummary>;
	counts: SubscriptionGroupCounts;
}

export interface SubscriptionGroupsEvent extends IDHANEvent {
	type: "subscription_groups";
	groups: Keyed<SubscriptionGroupSummary>;
}

export interface SubscriptionGroupEvent extends IDHANEvent {
	type: "subscription_group";
	groups: Keyed<SubscriptionGroupState>;
}

export interface SubscriptionStartedEvent extends IDHANEvent {
	type: "subscription_started";
	group_id: number;
	subscription_id: number;
}

export interface SubscriptionFinishedEvent extends IDHANEvent {
	type: "subscription_finished";
	group_id: number;
	subscription_id: number;
	finished_at: number | null;
	error: string | null;
}

const notify_delay_ms = 16;

export class Subscriptions {
	public version = 0;
	public group_list?: Keyed<SubscriptionGroupSummary>;
	private readonly client: IDHANClient;
	private listeners = new Set<() => void>();
	private notify_timer?: ReturnType<typeof setTimeout>;
	private watching_group_list = false;
	private readonly watched_groups = new Set<number>();
	private groups: Keyed<SubscriptionGroupState> = {};

	constructor(client: IDHANClient) {
		this.client = client;

		const events = client.event_stream.events;
		events.on("subscription_groups", state => {
			this.group_list = state.groups;
			this.changed();
		});
		events.on("subscription_group", state => {
			this.groups = state.groups;
			this.changed();
		});
		events.onPartial("subscription_group", () => {
		}, changes => {
			for (const id of deletedIds(changes.remove?.groups, changes.groups))
				this.watched_groups.delete(id);
		});
		events.on("auth", auth => {
			if (auth.authed)
				this.resubscribe();
		});
		events.on("resync", () => this.resubscribe());
	}

	public group(id: number): SubscriptionGroupState | undefined {
		return this.watched_groups.has(id) ? this.groups[id] : undefined;
	}

	public isWatchingGroupList(): boolean {
		return this.watching_group_list;
	}

	public isWatchingGroup(id: number): boolean {
		return this.watched_groups.has(id);
	}

	public async watchGroupList(watch: boolean) {
		this.watching_group_list = watch;
		if (!watch)
			this.group_list = undefined;
		this.changed();

		const type = watch ? "subscribe_subscription_groups" : "unsubscribe_subscription_groups";
		await this.client.event_stream.sendExpectResponse({type});
	}

	public async watchGroup(id: number, watch: boolean) {
		if (watch)
			this.watched_groups.add(id);
		else
			this.watched_groups.delete(id);
		this.changed();

		const type = watch ? "subscribe_subscription_group" : "unsubscribe_subscription_group";
		await this.client.event_stream.sendExpectResponse({type, group_id: id});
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

		if (this.watching_group_list)
			requests.push({type: "subscribe_subscription_groups"});
		for (const id of this.watched_groups)
			requests.push({type: "subscribe_subscription_group", group_id: id});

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
