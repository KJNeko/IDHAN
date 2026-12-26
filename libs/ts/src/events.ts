import type {IDHANLogEvent} from './Logger.js';
import type {Keyed} from './state.js';
import type {TypedEmitter} from './TypedEmitter.js';

export interface IDHANEvent {
	type: string;
	uid?: string;
	/** Unsigned 64-bit sequence, kept as decimal digits for JSON serialization. */
	seq?: string;
}

export interface AuthEvent extends IDHANEvent {
	type: "auth";
	authed: boolean;
	session_id?: string;
	resumed?: boolean;
}

export interface ResyncEvent extends IDHANEvent {
	type: "resync";
}

export interface IDHANErrorEvent extends IDHANEvent {
	type: "error";
	message: string;
}

export interface SessionCounts {
	pending: number;
	running: number;
	completed: number;
	failed: number;
	unresolved?: number;
	canceled: number;
	skipped: number;
	unavailable?: number;
}

export type SessionItemStatus =
	"pending"
	| "active"
	| "completed"
	| "failed_error"
	| "canceled"
	| "unavailable"
	| "skipped"
	| "skipped_unparsable";

export interface SessionItemRecord {
	imported_time: number | null;
	existing: boolean | null;
}

export interface SessionCreatedEvent extends IDHANEvent {
	type: "session_created";
	session_id: number;
	name: string;
	is_subscription: boolean;
}

export interface SessionRenamedEvent extends IDHANEvent {
	type: "session_renamed";
	session_id: number;
	name: string;
}

export interface SessionRemovedEvent extends IDHANEvent {
	type: "session_removed";
	session_id: number;
}

export interface SessionStateEvent extends IDHANEvent {
	type: "session_state";
	session_id: number;
	active: boolean;
}

export interface SessionCountsEvent extends IDHANEvent {
	type: "session_counts";
	session_id: number;
	counts: SessionCounts;
}

export interface ItemAddedEvent extends IDHANEvent {
	type: "item_added";
	session_id: number;
	item_id: number;
	parent_id: number | null;
	created_at: number;
	url: string | null;
	generator_invocation: Record<string, unknown> | null;
}

export interface ItemStatusEvent extends IDHANEvent {
	type: "item_status";
	session_id: number;
	item_id: number;
	status: SessionItemStatus;
	finished_at: number | null;
	error_message: string | null;
	unavailable_reason?: string | null;
	error_silenced?: boolean;
}

export interface ItemRecordsEvent extends IDHANEvent {
	type: "item_records";
	session_id: number;
	item_id: number;
	records: Keyed<SessionItemRecord>;
}

export interface SubscriptionGroupSettings {
	name: string;
	generator: string;
	site_id: string | null;
	interval_seconds: number;
	min_interval_seconds: number;
	max_interval_seconds: number;
	target_files_per_check: number;
	max_running: number;
	idle_seconds: number;
	death_post_count: number;
	death_period_seconds: number;
	idle_until: number | null;
	enabled: boolean;
}

export interface SubscriptionGroupCounts {
	total: number;
	running: number;
	queued: number;
	failed: number;
	dead: number;
	disabled: number;
	last_finished_at: number | null;
}

export interface GroupCreatedEvent extends IDHANEvent {
	type: "group_created";
	group_id: number;
	settings: SubscriptionGroupSettings;
}

export interface GroupUpdatedEvent extends IDHANEvent {
	type: "group_updated";
	group_id: number;
	settings: SubscriptionGroupSettings;
}

export interface GroupRemovedEvent extends IDHANEvent {
	type: "group_removed";
	group_id: number;
}

export interface GroupCountsEvent extends IDHANEvent {
	type: "group_counts";
	group_id: number;
	counts: SubscriptionGroupCounts;
}

export interface SubscriptionStateEvent extends IDHANEvent {
	type: "subscription_state";
	group_id: number;
	subscription_id: number;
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
	/** The newest post seen, in unix seconds; a subscription dies when this is too long ago. Absent from older servers. */
	latest_post_at?: number | null;
	/** Distinct records the subscription has linked. */
	record_count: number;
	/** Known bytes across distinct records, preserved as a decimal string. */
	record_size_bytes?: string;
	/** When the scheduler next runs it, in unix seconds. */
	next_run_at: number;
}

export interface SubscriptionRemovedEvent extends IDHANEvent {
	type: "subscription_removed";
	group_id: number;
	subscription_id: number;
}

/** Current run only. The root generator counts as one item and total can grow. */
export interface SubscriptionProgressEvent extends IDHANEvent {
	type: "subscription_progress";
	session_id: number;
	subscription_id: number;
	run_id: number;
	done: number;
	total: number;
	failed: number;
}

/** Newly committed links, including links to records already in the library. No snapshot. */
export interface SubscriptionRecordsAddedEvent extends IDHANEvent {
	type: "subscription_records_added";
	session_id: number;
	subscription_id: number;
	record_ids: number[];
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
	/** Files newly imported in this run, if a run result was recorded. */
	imported_count: number | null;
}

export interface WorkerRuntime {
	active_sessions: number;
	queued_items: number;
	active_items: number;
	queued_requests: number;
	active_requests: number;
}

export interface WorkerStatsEvent extends IDHANEvent {
	type: "worker_stats";
	observed_at_ms: number;
	runtime: WorkerRuntime;
	sessions: Record<string, unknown>[];
	network: Record<string, unknown>;
}

export type StateEvent =
	| SessionCreatedEvent
	| SessionRenamedEvent
	| SessionRemovedEvent
	| SessionStateEvent
	| SessionCountsEvent
	| ItemAddedEvent
	| ItemStatusEvent
	| ItemRecordsEvent
	| GroupCreatedEvent
	| GroupUpdatedEvent
	| GroupRemovedEvent
	| GroupCountsEvent
	| SubscriptionStateEvent
	| SubscriptionRemovedEvent
	| SubscriptionProgressEvent
	| SubscriptionRecordsAddedEvent
	| SubscriptionStartedEvent
	| SubscriptionFinishedEvent
	| WorkerStatsEvent;

export type StateEventName = StateEvent["type"];

export interface SnapshotEvent extends IDHANEvent {
	type: "snapshot";
	events: StateEvent[];
}

export type IDHANEvents = {
	[K in StateEventName]: Extract<StateEvent, { type: K }>;
} & {
	'log': IDHANLogEvent;
	'auth': AuthEvent;
	'resync': ResyncEvent;
	'snapshot': SnapshotEvent;
};

export type EventEmitter = TypedEmitter<IDHANEvents>;
