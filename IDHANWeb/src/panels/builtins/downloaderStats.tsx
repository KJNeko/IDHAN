import {useEffect, useState} from 'react';
import {EVENT_STREAMS, watchEvents} from '../../api/client';
import {Badge, Facts, formatInterval, Time} from './downloaderUi';

export interface QueueStats {
	queued: number;
	itemIds: number[];
	activeItemId: number | null;
}

export interface ParserQueueStats extends QueueStats {
	parser: string | null;
}

export interface SessionQueueStats {
	sessionId: number;
	queuedItems: number;
	activeItems: number;
	incoming: QueueStats;
	imports: Omit<QueueStats, 'activeItemId'> & { activeItemIds: number[] };
	parsers: ParserQueueStats[];
}

export interface RateLimit {
	requests: number;
	windowSeconds: number;
	spread: boolean;
}

export interface HostLaneStats {
	key: string;
	host: string;
	concurrency: number;
	rate: RateLimit | null;
	queued: number;
	active: number;
	saturated: boolean;
	backoffMs: number;
	readyAtMs: number;
	pausedUntilMs: number | null;
}

export interface DownloaderStats {
	observedAtMs: number;
	activeSessions: number;
	queuedItems: number;
	activeItems: number;
	queuedRequests: number;
	activeRequests: number;
	connectionLimits: { perHost: number; total: number } | null;
	draining: boolean;
	sessions: ReadonlyMap<number, SessionQueueStats>;
	lanes: HostLaneStats[];
}

type Json = Record<string, unknown>;

function asObject(value: unknown): Json {
	return typeof value === 'object' && value !== null && !Array.isArray(value) ? value as Json : {};
}

function asNumber(value: unknown): number {
	return typeof value === 'number' && Number.isFinite(value) ? value : 0;
}

function asIds(value: unknown): number[] {
	return Array.isArray(value) ? value.filter((entry): entry is number => typeof entry === 'number') : [];
}

function parseQueue(value: unknown): QueueStats {
	const queue = asObject(value);
	const activeItemId = typeof queue.active_item_id === 'number' ? queue.active_item_id : null;
	return {queued: asNumber(queue.queued), itemIds: asIds(queue.item_ids), activeItemId};
}

function parseSession(value: unknown): SessionQueueStats | null {
	const session = asObject(value);
	if (typeof session.session_id !== 'number') return null;

	const parsers = Array.isArray(session.parser_queues) ? session.parser_queues : [];
	const imports = asObject(session.import_queue);
	return {
		sessionId: session.session_id,
		queuedItems: asNumber(session.queued_items),
		activeItems: asNumber(session.active_items),
		incoming: parseQueue(session.incoming),
		imports: {
			queued: asNumber(imports.queued),
			itemIds: asIds(imports.item_ids),
			activeItemIds: asIds(imports.active_item_ids)
		},
		parsers: parsers.map((entry) => {
			const parser = asObject(entry).parser;
			return {...parseQueue(entry), parser: typeof parser === 'string' ? parser : null};
		}),
	};
}

function parseLane(key: string, value: unknown): HostLaneStats {
	const lane = asObject(value);
	const rate = lane.rate === null || lane.rate === undefined ? null : asObject(lane.rate);
	return {
		key,
		host: typeof lane.host === 'string' ? lane.host : key,
		concurrency: asNumber(lane.concurrency),
		rate: rate && {
			requests: asNumber(rate.requests),
			windowSeconds: asNumber(rate.window_seconds),
			spread: rate.spread === true,
		},
		queued: asNumber(lane.queued),
		active: asNumber(lane.active),
		saturated: lane.saturated === true,
		backoffMs: asNumber(lane.backoff_ms),
		readyAtMs: asNumber(lane.ready_at_ms),
		pausedUntilMs: typeof lane.paused_until_ms === 'number' ? lane.paused_until_ms : null,
	};
}

export function lanePaused(lane: HostLaneStats, nowMs: number): boolean {
	return lane.pausedUntilMs !== null && lane.pausedUntilMs > nowMs;
}

export function laneBackingOff(lane: HostLaneStats, nowMs: number): boolean {
	return lane.backoffMs > 0 && lane.readyAtMs > nowMs;
}

/** A lane with work, or one held back by a pause or backoff. */
export function laneNeedsAttention(lane: HostLaneStats, nowMs: number): boolean {
	const busy = lane.active > 0 || lane.queued > 0;
	return busy || lanePaused(lane, nowMs) || laneBackingOff(lane, nowMs);
}

/** Busy lanes first, then held lanes, then idle ones; more waiting requests sort earlier. */
export function laneOrder(left: HostLaneStats, right: HostLaneStats, nowMs: number): number {
	const rank = (lane: HostLaneStats) => {
		if (lane.active > 0 || lane.queued > 0) return 0;
		if (laneNeedsAttention(lane, nowMs)) return 1;
		return 2;
	};
	return rank(left) - rank(right) || right.queued - left.queued || left.host.localeCompare(right.host);
}

export function parseDownloaderStats(payload: Json): DownloaderStats {
	const runtime = asObject(payload.runtime);
	const network = asObject(payload.network);
	const limits = asObject(network.connection_limits);
	const hasLimits = typeof limits.per_host === 'number' && typeof limits.total === 'number';

	const sessions = new Map<number, SessionQueueStats>();
	for (const entry of Array.isArray(payload.sessions) ? payload.sessions : []) {
		const session = parseSession(entry);
		if (session) sessions.set(session.sessionId, session);
	}

	const observedAtMs = asNumber(payload.observed_at_ms);
	const lanes = Object.entries(asObject(network.host_lanes))
	.map(([key, lane]) => parseLane(key, lane))
	.toSorted((left, right) => laneOrder(left, right, observedAtMs));

	return {
		observedAtMs,
		activeSessions: asNumber(runtime.active_sessions),
		queuedItems: asNumber(runtime.queued_items),
		activeItems: asNumber(runtime.active_items),
		queuedRequests: asNumber(runtime.queued_requests),
		activeRequests: asNumber(runtime.active_requests),
		connectionLimits: hasLimits ? {perHost: asNumber(limits.per_host), total: asNumber(limits.total)} : null,
		draining: network.draining === true,
		sessions,
		lanes,
	};
}

/** The latest downloader.stats snapshot; the server replays the last one to new subscribers. */
export function useDownloaderStats(): DownloaderStats | null {
	const [stats, setStats] = useState<DownloaderStats | null>(null);

	useEffect(() => watchEvents({
		onOpen: () => setStats(null),
		onError: () => setStats(null),
		onEvent: ({type, payload}) => {
			if (type === 'downloader.stats') setStats(parseDownloaderStats(payload));
		},
	}, [EVENT_STREAMS.downloader]), []);

	return stats;
}

function formatMs(ms: number): string {
	return formatInterval(Math.max(1, Math.ceil(ms / 1000)));
}

/** A rough duration such as `45s`, `12m`, or `3h 20m`. */
export function formatEta(ms: number): string {
	const seconds = Math.max(1, Math.round(ms / 1000));
	if (seconds < 60) return `${seconds}s`;

	const minutes = Math.round(seconds / 60);
	if (minutes < 60) return `${minutes}m`;

	const hours = Math.floor(minutes / 60);
	const remainder = minutes % 60;
	return remainder === 0 ? `${hours}h` : `${hours}h ${remainder}m`;
}

/**
 * A lower-bound guess at when the last waiting request starts, once any pause or backoff ends.
 * Spread lanes start one request per window / requests; others start a batch of `requests` per window.
 */
export function laneEtaMs(lane: HostLaneStats, nowMs: number): number | null {
	const rate = lane.rate;
	if (!rate || rate.requests <= 0 || lane.queued === 0) return null;

	const windowMs = rate.windowSeconds * 1000;
	const startMs = Math.max(nowMs, lane.readyAtMs, lane.pausedUntilMs ?? 0);
	const remainingMs = rate.spread
		? (lane.queued - 1) * windowMs / rate.requests
		: (Math.ceil(lane.queued / rate.requests) - 1) * windowMs;

	return startMs - nowMs + remainingMs;
}

function rateLabel(rate: RateLimit | null): string | null {
	if (!rate || rate.requests === 0) return null;
	return `${rate.requests} per ${formatInterval(rate.windowSeconds)}`;
}

function HostLane({lane, nowMs}: { lane: HostLaneStats; nowMs: number }) {
	const paused = lanePaused(lane, nowMs);
	const backingOff = !paused && laneBackingOff(lane, nowMs);
	const busy = lane.active > 0 || lane.queued > 0;
	const etaMs = laneEtaMs(lane, nowMs);

	return (
		<li className="process">
			<div className="process-heading">
				<strong className="truncate" title={lane.host}>{lane.host}</strong>
				{paused && <Badge label="Paused" tone="warn"/>}
				{backingOff && <Badge label={`Backoff ${formatMs(lane.backoffMs)}`} tone="warn"/>}
				{!paused && !backingOff && lane.saturated && <Badge label="Saturated" tone="active"/>}
				{!paused && !backingOff && !lane.saturated &&
                    <Badge label={busy ? 'Busy' : 'Idle'} tone={busy ? 'active' : 'neutral'}/>}
			</div>
			<Facts>{[
				`${lane.active}/${lane.concurrency || '?'} active`,
				`${lane.queued.toLocaleString()} waiting`,
				etaMs !== null && `ETA ~${formatEta(etaMs)}`,
				rateLabel(lane.rate),
				paused && <Time seconds={lane.pausedUntilMs! / 1000} prefix="Resumes"/>,
				backingOff && <Time seconds={lane.readyAtMs / 1000} prefix="Ready"/>,
			]}</Facts>
		</li>
	);
}

export function DownloaderRuntime({stats}: { stats: DownloaderStats | null }) {
	if (!stats) return <p className="empty">No downloader activity reported yet.</p>;

	const nowMs = stats.observedAtMs;

	return (
		<section className="item-attempt">
			<div className="process-heading">
				<h3>Downloader</h3>
				{stats.draining && <Badge label="Draining" tone="warn"/>}
			</div>
			<Facts>{[
				`${stats.activeSessions.toLocaleString()} active ${stats.activeSessions === 1 ? 'session' : 'sessions'}`,
				`${stats.activeItems.toLocaleString()} items running`,
				`${stats.queuedItems.toLocaleString()} items queued`,
				`${stats.activeRequests.toLocaleString()} requests running`,
				`${stats.queuedRequests.toLocaleString()} requests waiting`,
				stats.connectionLimits &&
				`Limits ${stats.connectionLimits.perHost} per host, ${stats.connectionLimits.total} total`,
			]}</Facts>
			{stats.lanes.length > 0 && (
				<ul className="process-list">
					{stats.lanes.map((lane) => <HostLane key={lane.key} lane={lane} nowMs={nowMs}/>)}
				</ul>
			)}
		</section>
	);
}

function QueueRow({label, queue, running}: {
	label: string;
	queue: Pick<QueueStats, 'queued' | 'itemIds'>;
	running: readonly number[];
}) {
	return (
		<li className="process">
			<div className="process-heading">
				<strong className="truncate" title={label}>{label}</strong>
				<Badge label={running.length > 0 ? 'Running' : 'Waiting'}
					   tone={running.length > 0 ? 'active' : 'neutral'}/>
			</div>
			<Facts>{[
				running.length > 0 && `Running ${running.map((id) => `#${id}`).join(', ')}`,
				`${queue.queued.toLocaleString()} queued`,
				queue.itemIds.length > 0 && `Next #${queue.itemIds[0]}`,
			]}</Facts>
		</li>
	);
}

/** The session's in-memory queues; items only reach the database as active when their queue starts them. */
export function SessionQueues({queues}: { queues: SessionQueueStats | undefined }) {
	if (!queues) return null;

	const busyParsers = queues.parsers.filter((queue) => queue.queued > 0 || queue.activeItemId !== null);
	const busyImports = queues.imports.queued > 0 || queues.imports.activeItemIds.length > 0;

	return (
		<section className="item-attempt">
			<h3>Queues</h3>
			<Facts>{[
				`${queues.activeItems.toLocaleString()} running`,
				`${queues.queuedItems.toLocaleString()} queued`,
				queues.incoming.queued > 0 && `${queues.incoming.queued.toLocaleString()} not yet routed`,
			]}</Facts>
			{(busyParsers.length > 0 || busyImports) && (
				<ul className="process-list">
					{busyParsers.map((queue, index) => (
						<QueueRow key={queue.parser ?? `unmatched-${index}`} label={queue.parser ?? 'No parser'}
								  queue={queue} running={queue.activeItemId === null ? [] : [queue.activeItemId]}/>
					))}
					{busyImports && <QueueRow label="File imports" queue={queues.imports}
                                              running={queues.imports.activeItemIds}/>}
				</ul>
			)}
		</section>
	);
}
