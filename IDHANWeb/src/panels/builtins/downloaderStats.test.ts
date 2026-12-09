import {describe, expect, it} from 'vitest';
import {
	formatEta,
	type HostLaneStats,
	laneEtaMs,
	laneNeedsAttention,
	parseDownloaderStats,
} from './downloaderStats';

const now = 1_700_000_000_000;

function lane(overrides: Partial<HostLaneStats>): HostLaneStats {
	return {
		key: 'example.test', host: 'example.test', concurrency: 2, rate: null, queued: 0, active: 0,
		saturated: false, backoffMs: 0, readyAtMs: 0, pausedUntilMs: null, ...overrides,
	};
}

describe('downloader stats', () => {
	const payload = {
		type: 'downloader.stats',
		observed_at_ms: now,
		runtime: {active_sessions: 1, queued_items: 12, active_items: 2, queued_requests: 3, active_requests: 1},
		sessions: [{
			session_id: 7,
			queued_items: 12,
			active_items: 2,
			incoming: {queued: 0, item_ids: []},
			import_queue: {queued: 0, item_ids: [], active_item_ids: [39, 40]},
			parser_queues: [{parser: 'e621', queued: 10, item_ids: [10, 11], active_item_id: 9}],
		}, {queued_items: 1}],
		network: {
			active_requests: 1,
			draining: false,
			connection_limits: {per_host: 2, total: 16},
			host_lanes: {
				'idle.test': {host: 'idle.test', concurrency: 2, queued: 0, active: 0, backoff_ms: 0, ready_at_ms: 0},
				'e621.net': {
					host: 'e621.net', concurrency: 1, rate: {requests: 1, window_seconds: 2, spread: true},
					queued: 3, active: 1, saturated: true, backoff_ms: 0, ready_at_ms: now,
				},
			},
		},
	};

	it('reads totals, per-session queues, and host lanes', () => {
		const stats = parseDownloaderStats(payload);

		expect(stats.queuedItems).toBe(12);
		expect(stats.connectionLimits).toEqual({perHost: 2, total: 16});
		expect([...stats.sessions.keys()]).toEqual([7]);

		const session = stats.sessions.get(7)!;
		expect(session.parsers).toEqual([{parser: 'e621', queued: 10, itemIds: [10, 11], activeItemId: 9}]);
		expect(session.imports.activeItemIds).toEqual([39, 40]);

		expect(stats.lanes.map((entry) => entry.host)).toEqual(['e621.net', 'idle.test']);
		expect(stats.lanes[0]!.rate).toEqual({requests: 1, windowSeconds: 2, spread: true});
	});

	it('tolerates a sparse payload', () => {
		const stats = parseDownloaderStats({type: 'downloader.stats'});
		expect(stats.sessions.size).toBe(0);
		expect(stats.lanes).toEqual([]);
		expect(stats.connectionLimits).toBeNull();
	});

	it('flags busy, paused, and backing off lanes, but not idle or recovered ones', () => {
		expect(laneNeedsAttention(lane({queued: 1}), now)).toBe(true);
		expect(laneNeedsAttention(lane({pausedUntilMs: now + 1000}), now)).toBe(true);
		expect(laneNeedsAttention(lane({backoffMs: 5000, readyAtMs: now + 5000}), now)).toBe(true);

		expect(laneNeedsAttention(lane({}), now)).toBe(false);
		expect(laneNeedsAttention(lane({pausedUntilMs: now - 1000}), now)).toBe(false);
		expect(laneNeedsAttention(lane({backoffMs: 5000, readyAtMs: now - 1}), now)).toBe(false);
	});

	it('guesses an ETA from whole rate windows, after any pause or backoff', () => {
		const burst = {rate: {requests: 3, windowSeconds: 10, spread: false}, queued: 30};
		const spread = {rate: {requests: 3, windowSeconds: 10, spread: true}, queued: 30};

		expect(laneEtaMs(lane(burst), now)).toBe(90_000);
		expect(laneEtaMs(lane({...burst, queued: 3}), now)).toBe(0);
		expect(laneEtaMs(lane({...burst, queued: 4}), now)).toBe(10_000);
		expect(laneEtaMs(lane(spread), now)).toBeCloseTo(96_666.67, 1);

		expect(laneEtaMs(lane({...burst, backoffMs: 5000, readyAtMs: now + 5000}), now)).toBe(95_000);
		expect(laneEtaMs(lane({...burst, pausedUntilMs: now + 10_000}), now)).toBe(100_000);

		expect(laneEtaMs(lane({queued: 30}), now)).toBeNull();
		expect(laneEtaMs(lane({...burst, queued: 0}), now)).toBeNull();
		expect(laneEtaMs(lane({...burst, rate: {requests: 0, windowSeconds: 10, spread: false}}), now)).toBeNull();
	});

	it('formats rough ETAs', () => {
		expect(formatEta(400)).toBe('1s');
		expect(formatEta(45_000)).toBe('45s');
		expect(formatEta(12 * 60_000)).toBe('12m');
		expect(formatEta(3 * 3_600_000)).toBe('3h');
		expect(formatEta(3 * 3_600_000 + 20 * 60_000)).toBe('3h 20m');
	});
});
