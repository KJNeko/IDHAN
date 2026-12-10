import type {DownloadSessionEvent, DownloadSessionsEvent} from './DownloadSessions.js';
import type {IDHANLogEvent} from './Logger.js';
import type {RemoveTree} from './state.js';
import type {TypedEmitter} from './TypedEmitter.js';
import type {
	SubscriptionFinishedEvent,
	SubscriptionGroupEvent,
	SubscriptionGroupsEvent,
	SubscriptionStartedEvent
} from './Subscriptions.js';

export interface IDHANEvent {
	type: string;
	uid?: string;
	seq: number;
	partial?: boolean;
	remove?: RemoveTree;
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

export type IDHANEvents = {
	'log': IDHANLogEvent;
	'auth': AuthEvent;
	'resync': ResyncEvent;
	'subscription_groups': SubscriptionGroupsEvent;
	'subscription_group': SubscriptionGroupEvent;
	'subscription_started': SubscriptionStartedEvent;
	'subscription_finished': SubscriptionFinishedEvent;
	'download_sessions': DownloadSessionsEvent;
	'download_session': DownloadSessionEvent;
}

export type EventEmitter = TypedEmitter<IDHANEvents>;
