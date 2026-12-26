import {Http, jsonBody, query} from './Http.js';
import type {SubscriptionGroupSettings} from './events.js';
import type {IntegerFields} from './internal/integers.js';
import type {RecordID} from './ids.js';

const subscriptionSizes: IntegerFields = {
	keys: ['record_size_bytes'],
	include: parent => 'record_count' in parent && 'id' in parent
};

/** A subscription the server suggests, because files downloaded outside any subscription point to it. */
export interface SubscriptionRecommendation {
	id: number;
	/** Matches a group's generator, such as `gelbooru:search`. */
	generator: string;
	site_id: string;
	parameters: Record<string, string | number>;
	label: string | null;
	disabled: boolean;
	/** The files that recommend it, most first. */
	record_ids: number[];
}

/** A subscription's place in the scheduler: when it next runs and whether it can. */
export interface ScheduledSubscription {
	id: number;
	enabled: boolean;
	dead: boolean;
	/** Known bytes across all distinct linked records, independent of the preview limit. */
	record_size_bytes?: bigint;
	/** Running now. */
	active: boolean;
	/** Waiting for a free slot in its group. */
	pending: boolean;
	/** Unix seconds. */
	next_run_at: number;
}

export type GroupSettingsChange = Partial<Omit<SubscriptionGroupSettings, 'generator' | 'site_id' | 'idle_until'>> & {
	site_id?: string;
};

export interface ScheduledGroup {
	id: number;
	name: string;
	items: ScheduledSubscription[];
}

export class SubscriptionApi {
	constructor(private readonly http: Http) {
	}

	public schedule(signal?: AbortSignal): Promise<ScheduledGroup[]> {
		return this.http.json('/subscriptions?include_records=false', {signal}, subscriptionSizes);
	}

	public groupsWithRecords(signal?: AbortSignal, record_limit?: number): Promise<(Omit<ScheduledGroup, 'items'> & {
		items: (ScheduledSubscription & { record_ids: RecordID[] })[]
	})[]> {
		return this.http.json('/subscriptions' + query({
			include_records: true,
			record_limit
		}), {signal}, subscriptionSizes);
	}

	/** Each subscription's snapshot is ascending. Only its last IDs can be among the newest. */
	public async newestGroupRecords(count: number, signal?: AbortSignal): Promise<Map<number, RecordID[]>> {
		if (count <= 0) return new Map();
		const groups = await this.groupsWithRecords(signal, count);
		const previews = new Map<number, RecordID[]>();
		for (const group of groups) {
			const candidates = group.items.flatMap(item => item.record_ids.slice(-count));
			previews.set(group.id, [...new Set(candidates)].sort((a, b) => b - a).slice(0, count));
		}
		return previews;
	}

	public recommendations(options: {
		limit?: number
	} = {}, signal?: AbortSignal): Promise<SubscriptionRecommendation[]> {
		return this.http.json('/subscriptions/recommendations' + query(options), {signal});
	}

	public records(id: number, options: { limit?: number } = {}, signal?: AbortSignal): Promise<RecordID[]> {
		return this.http.json(`/subscriptions/${id}/records` + query(options), {signal});
	}

	public createSubscription(groupId: number, parameters: SubscriptionRecommendation['parameters'], enabled = true): Promise<{
		id: number
	}> {
		return this.http.json(`/subscriptions/groups/${groupId}/add`, jsonBody({parameters, enabled}));
	}

	public async add(groupId: number, parameters: SubscriptionRecommendation['parameters'], enabled = true): Promise<void> {
		await this.createSubscription(groupId, parameters, enabled);
	}

	public generators(signal?: AbortSignal): Promise<{
		key: string;
		parser: string;
		generator: string;
		sites: string[];
	}[]> {
		return this.http.json('/downloader/generators', {signal});
	}

	public createGroup(group: { name: string; parser: string; generator: string; site_id?: string }): Promise<{
		id: number
	}> {
		return this.http.json('/subscriptions/groups/create', jsonBody(group));
	}

	public async deleteGroup(id: number): Promise<void> {
		await this.http.response(`/subscriptions/groups/${id}/delete`, {method: 'DELETE'});
	}

	public async deleteSubscription(id: number): Promise<void> {
		await this.http.response(`/subscriptions/${id}/delete`, {method: 'DELETE'});
	}

	public updateGroup(groupId: number, change: GroupSettingsChange): Promise<void> {
		return this.http.update(`/subscriptions/groups/${groupId}/update`, change);
	}

	public async run(id: number): Promise<void> {
		const response = await this.http.response(`/subscriptions/${id}/run`, {method: 'POST'});
		await response.text();
	}

	public setRecommendationDisabled(id: number, disabled: boolean): Promise<void> {
		return this.http.update(`/subscriptions/recommendations/${id}/update`, {disabled});
	}
}
