import {describe, expect, it} from 'vitest';
import {ApiError} from '../../api/client';
import type {
	DownloaderGeneratorParameter,
	DownloadSessionStatus,
	GeneratorParameters,
	SubscriptionStatus
} from '../../api/types';
import {orderSessions, sessionCounts, sessionHeading, sessionRecordIds, subscriptionsBySession} from './DownloadsPanel';
import {parseDownloaderStats} from './downloaderStats';
import {formatInterval, formatRelativeTime} from './downloaderUi';
import {expandParameterLines} from './generatorParameters';
import {addEachLine, isFailing, subscriptionState} from './SubscriptionsPanel';

const idleSession: DownloadSessionStatus = {
	id: 1, name: 'Downloads', is_subscription: false, active: false,
	pending: 0, running: 0, completed: 0, failed: 0, canceled: 0, skipped: 0,
};

const scheduled: SubscriptionStatus = {
	id: 4, parameters: {tags: 'cat'}, enabled: true, dead: false, run_requested: false,
	initial_sync_complete: true, next_run_at: 0, session_id: null, active: false, pending: false,
	last_finished_at: null, last_error: null, record_ids: [],
};

describe('download sessions', () => {
	it('uses live activity to put running sessions before errored and idle sessions', () => {
		const sessions = [
			{...idleSession, id: 7},
			{...idleSession, id: 2, failed: 1},
			{...idleSession, id: 3, active: true},
			{...idleSession, id: 4, failed: 1, is_subscription: true},
			{...idleSession, id: 6, failed: 1},
		];
		const live = parseDownloaderStats({sessions: [{session_id: 4, queued_items: 1}]}).sessions;
		const rows = orderSessions(sessions, live);

		expect(rows.map(({session, active, status}) => [session.id, active, status.label])).toEqual([
			[4, true, 'Running'],
			[6, false, 'Errored'],
			[2, false, 'Errored'],
			[7, false, 'Idle'],
			[3, false, 'Idle'],
		]);
		expect(orderSessions(sessions)[0]?.session.id).toBe(3);
		expect(orderSessions(sessions, new Map())[0]?.status.label).toBe('Errored');
	});

	it('lists only non-zero counts, running first', () => {
		expect(sessionCounts(idleSession)).toEqual(['No work']);
		expect(sessionCounts({...idleSession, running: 2, failed: 1, completed: 1200}))
		.toEqual(['2 running', `${(1200).toLocaleString()} completed`, '1 failed']);
	});

	it('collects each record once across items', () => {
		const item = (id: number, records: number[]) => ({
			id, parent_id: null, status: 'completed', created_at: 0, finished_at: 0, error_message: null,
			url: null, tags: null, generator_invocation: null,
			record_ids: records.map((record_id) => ({record_id, imported_time: null, existing: null})),
		});
		expect(sessionRecordIds([item(1, [5, 6]), item(2, [6, 7])])).toEqual([5, 6, 7]);
	});

	it('names subscription sessions after their parameters, group, and source', () => {
		const session: DownloadSessionStatus = {
			...idleSession,
			id: 12,
			name: 'Subscription #9 / 0f1e',
			is_subscription: true
		};
		const subscriptions = subscriptionsBySession([{
			id: 2, name: 'Pixiv artists', generator: 'pixiv:user', site_id: null, interval_seconds: 86400,
			target_files_per_check: 4, max_running: 1, idle_seconds: 3600, idle_until: null, enabled: true,
			items: [
				{...scheduled, id: 9, session_id: 12, parameters: {id: '123', locale: 'en'}},
				{...scheduled, id: 10, session_id: null},
			],
		}]);
		const subscription = subscriptions.get(12);
		const pixiv = {
			key: 'pixiv:user', parser: 'pixiv', generator: 'user', sites: [],
			parameters: [
				{key: 'id', name: 'ID', type: 'string', optional: false},
				{key: 'locale', name: 'Locale', type: 'string', optional: true},
			] satisfies DownloaderGeneratorParameter[],
		};

		expect([...subscriptions.keys()]).toEqual([12]);
		expect(sessionHeading(session, subscription, [pixiv])).toEqual({
			title: 'ID: 123 · Locale: en',
			facts: ['Pixiv artists', 'pixiv · User'],
		});
		expect(sessionHeading(session, subscription, [])).toEqual({
			title: 'id=123 · locale=en',
			facts: ['Pixiv artists', 'pixiv:user'],
		});
		expect(sessionHeading(session, undefined, [pixiv])).toEqual({title: 'Subscription #9 / 0f1e', facts: []});
	});
});

describe('subscriptions', () => {
	it('prefers running over every other state', () => {
		expect(subscriptionState({...scheduled, active: true, dead: true}).label).toBe('Checking');
		expect(subscriptionState({...scheduled, active: true, initial_sync_complete: false}).label).toBe('Syncing');
	});

	it('reports dead, disabled, queued, and failing subscriptions', () => {
		expect(subscriptionState({...scheduled, dead: true}).label).toBe('Dead');
		expect(subscriptionState({...scheduled, enabled: false}).label).toBe('Paused');
		expect(subscriptionState({...scheduled, enabled: false}, false).label).toBe('Paused by group');
		expect(subscriptionState({...scheduled, run_requested: true}).label).toBe('Queued');
		expect(subscriptionState({...scheduled, last_error: 'HTTP 503'}).label).toBe('Last check failed');
		expect(subscriptionState(scheduled).label).toBe('Scheduled');
	});

	it('keeps dead subscriptions apart from failing ones', () => {
		expect(subscriptionState({...scheduled, dead: true}).tone).toBe('neutral');
		expect(isFailing({...scheduled, dead: true})).toBe(false);
		expect(isFailing({...scheduled, dead: true, last_error: 'HTTP 503'})).toBe(false);
		expect(isFailing({...scheduled, last_error: 'HTTP 503'})).toBe(true);
		expect(isFailing(scheduled)).toBe(false);
	});

	it('formats times relative to now', () => {
		const now = 1_700_000_000_000;
		expect(formatRelativeTime(now / 1000 + 3 * 3600, now)).toBe('in 3 hours');
		expect(formatRelativeTime(now / 1000 - 2 * 86400, now)).toBe('2 days ago');
		expect(formatRelativeTime(now / 1000 - 10, now)).toBe('just now');
	});

	it('formats intervals in the largest whole unit', () => {
		expect(formatInterval(86400)).toBe('1d');
		expect(formatInterval(7200)).toBe('2h');
		expect(formatInterval(90)).toBe('90s');
	});

	describe('adding several lines', () => {
		const parameters: DownloaderGeneratorParameter[] = [
			{key: 'tags', name: 'Tags', type: 'string', optional: false, pattern: '[a-z]+'},
		];

		it('adds the other lines when one is a duplicate or invalid', async () => {
			const sent: GeneratorParameters[] = [];
			const add = async (values: GeneratorParameters) => {
				if (values.tags === 'dog') throw new ApiError(409, 'The group already has a subscription with these parameters');
				if (values.tags === 'fox') throw new ApiError(503, 'Downloader is unavailable');
				sent.push(values);
			};

			const lines = expandParameterLines(parameters, {tags: 'cat\ndog\nBAD\nfox\nowl'});
			const results = await addEachLine(parameters, lines, add);

			expect(sent).toEqual([{tags: 'cat'}, {tags: 'owl'}]);
			expect(results.added).toBe(2);
			expect(results.failures.map((failure) => failure.value)).toEqual(['dog', 'BAD', 'fox']);
			expect(results.retry).toEqual(['BAD', 'fox']);
		});
	});
});
