import {type FormEvent, useCallback, useEffect, useMemo, useRef, useState} from 'react';
import {api, EVENT_STREAMS, watchEvents} from '../../api/client';
import type {
	DownloaderGenerator,
	DownloadSessionError,
	DownloadSessionItem,
	DownloadSessionStatus,
} from '../../api/types';
import type {HostApi, PanelProps} from '../../host/types';
import {DownloaderRuntime, type SessionQueueStats, SessionQueues, useDownloaderStats} from './downloaderStats';
import {Badge, errorText, Facts, Time} from './downloaderUi';
import {
	defaultParameters,
	GeneratorParameterFields,
	generatorLabel,
	parseParameters,
	type RawParameters,
} from './generatorParameters';
import {ImportStorageNotice, useImportStorage} from './importStorage';
import {parseNewlineUrlList} from './urlList';

const ITEM_STATUS: Record<string, { label: string; tone: string }> = {
	pending: {label: 'Pending', tone: 'neutral'},
	active: {label: 'Running', tone: 'active'},
	completed: {label: 'Completed', tone: 'good'},
	failed_error: {label: 'Failed', tone: 'bad'},
	canceled: {label: 'Canceled', tone: 'warn'},
	skipped: {label: 'Skipped', tone: 'neutral'},
};

const RETRYABLE = new Set(['completed', 'failed_error', 'canceled']);

const LIVE_STAGES: Record<string, string> = {
	'item.started': 'Started',
	'item.parsing': 'Parsing',
	'item.importing': 'Importing',
	'item.request.started': 'Preparing request',
	'item.request.waiting': 'Waiting for slot',
	'item.request.transfering': 'Awaiting reply',
	'item.request.responded': 'Receiving',
	'item.request.progress': 'Receiving',
};

const REFRESH_DELAY_MS = 750;

type StatusFilter = 'all' | keyof typeof ITEM_STATUS;

const SESSION_STATUS = {
	running: {label: 'Running', tone: 'active', rank: 0},
	errored: {label: 'Errored', tone: 'bad', rank: 1},
	idle: {label: 'Idle', tone: 'neutral', rank: 2},
};

export function orderSessions(
	sessions: readonly DownloadSessionStatus[],
	liveSessions?: ReadonlyMap<number, SessionQueueStats>,
) {
	return sessions.map((session) => {
		const active = liveSessions?.has(session.id) ?? session.active;
		const status = active ? SESSION_STATUS.running : session.failed > 0 ? SESSION_STATUS.errored : SESSION_STATUS.idle;
		return {session, active, status};
	}).sort((left, right) => left.status.rank - right.status.rank || right.session.id - left.session.id);
}

export function sessionCounts(session: DownloadSessionStatus): string[] {
	const counts = [
		[session.running, 'running'],
		[session.pending, 'pending'],
		[session.completed, 'completed'],
		[session.failed, 'failed'],
		[session.canceled, 'canceled'],
		[session.skipped, 'skipped'],
	] as const;
	const present = counts.filter(([count]) => count > 0);
	if (present.length === 0) return ['No work'];
	return present.map(([count, label]) => `${count.toLocaleString()} ${label}`);
}

function itemTitle(item: DownloadSessionItem): string {
	if (item.url) return item.url;

	const invocation = item.generator_invocation as { parser?: unknown; generator?: unknown } | null;
	if (invocation && typeof invocation.generator === 'string') {
		return `Generator ${String(invocation.parser ?? '')} · ${invocation.generator}`;
	}
	return `Item #${item.id}`;
}

export function sessionRecordIds(items: readonly DownloadSessionItem[]): number[] {
	const ids = new Set<number>();
	for (const item of items) {
		for (const record of item.record_ids) ids.add(record.record_id);
	}
	return [...ids];
}

/** Coalesces bursts of events into one call per key. */
function useDebounced(callback: (key: number) => void) {
	const timers = useRef(new Map<number, ReturnType<typeof setTimeout>>());
	const latest = useRef(callback);
	latest.current = callback;

	useEffect(() => {
		const pending = timers.current;
		return () => {
			for (const timer of pending.values()) clearTimeout(timer);
		};
	}, []);

	return useCallback((key: number) => {
		if (timers.current.has(key)) return;
		timers.current.set(key, setTimeout(() => {
			timers.current.delete(key);
			latest.current(key);
		}, REFRESH_DELAY_MS));
	}, []);
}

function AddWork({session, generators, canImport, checkStorage, onAdded}: {
	session: DownloadSessionStatus;
	generators: DownloaderGenerator[];
	canImport: boolean;
	checkStorage: () => Promise<boolean>;
	onAdded: () => void;
}) {
	const [urls, setUrls] = useState('');
	const [generatorKey, setGeneratorKey] = useState('');
	const [site, setSite] = useState('');
	const [values, setValues] = useState<RawParameters>({});
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);

	const generator = generators.find((entry) => entry.key === generatorKey);

	function chooseGenerator(key: string) {
		const chosen = generators.find((entry) => entry.key === key);
		setGeneratorKey(key);
		setSite('');
		setValues(chosen ? defaultParameters(chosen.parameters) : {});
	}

	async function submit(work: () => Promise<void>) {
		setBusy(true);
		setError(null);
		try {
			if (!await checkStorage()) return;
			await work();
			onAdded();
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	function submitUrls(event: FormEvent) {
		event.preventDefault();
		const list = parseNewlineUrlList(urls);
		void submit(async () => {
			await api.downloadSessions.add(session.id, {urls: list});
			setUrls('');
		});
	}

	function submitGenerator(event: FormEvent) {
		event.preventDefault();
		if (!generator) return;
		void submit(async () => {
			const params = parseParameters(generator.parameters, values);
			const request = {parser: generator.parser, generator: generator.generator, site_id: site || null, params};
			await api.downloadSessions.add(session.id, {generators: [request]});
		});
	}

	const disabled = busy || !canImport;

	return (
		<section className="item-attempt">
			<h3>Add work</h3>
			<form className="stack" onSubmit={submitUrls}>
                <textarea
					value={urls}
					rows={3}
					placeholder="One URL per line"
					aria-label="URLs to download"
					disabled={disabled}
					onChange={(event) => setUrls(event.target.value)}
				/>
				<div className="field-row">
					<button type="submit" disabled={disabled || parseNewlineUrlList(urls).length === 0}>
						Download URLs
					</button>
				</div>
			</form>

			{generators.length > 0 && (
				<form className="stack" onSubmit={submitGenerator}>
					<div className="field-row">
						<select value={generatorKey} aria-label="Generator" disabled={disabled}
								onChange={(event) => chooseGenerator(event.target.value)}>
							<option value="">Run a generator…</option>
							{generators.map((entry) => (
								<option key={entry.key} value={entry.key}>{generatorLabel(entry)}</option>
							))}
						</select>
						{generator && generator.sites.length > 1 && (
							<select value={site} aria-label="Site" disabled={disabled}
									onChange={(event) => setSite(event.target.value)}>
								<option value="">Default site</option>
								{generator.sites.map((entry) => <option key={entry} value={entry}>{entry}</option>)}
							</select>
						)}
					</div>
					{generator && (
						<>
							<GeneratorParameterFields parameters={generator.parameters} values={values}
													  disabled={disabled} onChange={setValues}/>
							<div className="field-row">
								<button type="submit" disabled={disabled}>Run generator</button>
							</div>
						</>
					)}
				</form>
			)}
			{error && <p className="item-error">{error}</p>}
		</section>
	);
}

export interface ItemNode {
	item: DownloadSessionItem;
	children: ItemNode[];
	/** Every node below this one, at any depth. */
	descendants: number;
	/** Status counts cover every item below, including ones a filter hides. */
	failedBelow: number;
	activeBelow: number;
	pendingBelow: number;
}

type BelowCounts = Pick<ItemNode, 'failedBelow' | 'activeBelow' | 'pendingBelow'>;

/**
 * Builds the work tree from parent_id. Items whose parent is not in the session become roots, as does
 * anything only reachable through a cycle. Every level is ordered by sortGroup (errors, running,
 * completed, incomplete); within a group roots are newest first and children keep discovery order.
 * A filter keeps matching items and the ancestors that lead to them.
 */
export function buildItemTree(items: readonly DownloadSessionItem[], keep?: (item: DownloadSessionItem) => boolean): ItemNode[] {
	const byId = new Map(items.map((item) => [item.id, item]));
	const childIds = new Map<number, DownloadSessionItem[]>();
	const rootItems: DownloadSessionItem[] = [];

	for (const item of items) {
		const hasParent = item.parent_id !== null && item.parent_id !== item.id && byId.has(item.parent_id);
		if (!hasParent) {
			rootItems.push(item);
			continue;
		}
		const siblings = childIds.get(item.parent_id!) ?? [];
		siblings.push(item);
		childIds.set(item.parent_id!, siblings);
	}

	const visited = new Set<number>();

	function build(item: DownloadSessionItem): { node: ItemNode | null; below: BelowCounts } {
		visited.add(item.id);

		const below: BelowCounts = {failedBelow: 0, activeBelow: 0, pendingBelow: 0};
		const built: ItemNode[] = [];
		for (const child of childIds.get(item.id) ?? []) {
			if (visited.has(child.id)) continue;

			const {node, below: childBelow} = build(child);
			below.failedBelow += Number(child.status === 'failed_error') + childBelow.failedBelow;
			below.activeBelow += Number(child.status === 'active') + childBelow.activeBelow;
			below.pendingBelow += Number(child.status === 'pending') + childBelow.pendingBelow;
			if (node) built.push(node);
		}
		const children = built.toSorted((left, right) => bySortGroup(left, right) || left.item.id - right.item.id);

		const matches = keep === undefined || keep(item);
		if (!matches && children.length === 0) return {node: null, below};

		const descendants = children.reduce((total, child) => total + 1 + child.descendants, 0);
		return {node: {item, children, descendants, ...below}, below};
	}

	const roots: ItemNode[] = [];
	const addRoot = (item: DownloadSessionItem) => {
		const {node} = build(item);
		if (node) roots.push(node);
	};

	for (const item of rootItems) addRoot(item);
	for (const item of items) {
		if (!visited.has(item.id)) addRoot(item);
	}

	return roots.toSorted((left, right) => bySortGroup(left, right) || right.item.id - left.item.id);
}

/** A completed item is only shown as completed once everything below it finished without failing. */
export function itemBadge(node: ItemNode): { label: string; tone: string } {
	const {item, activeBelow, pendingBelow, failedBelow} = node;
	const status = ITEM_STATUS[item.status] ?? {label: item.status, tone: 'neutral'};
	if (item.status !== 'completed') return status;

	if (activeBelow > 0) return ITEM_STATUS.active!;
	if (pendingBelow > 0) return ITEM_STATUS.pending!;
	if (failedBelow > 0) return {
		label: `${failedBelow.toLocaleString()} ${failedBelow === 1 ? 'error' : 'errors'}`,
		tone: 'bad'
	};
	return status;
}

export enum SortGroup {
	error,
	running,
	completed,
	incomplete,
}

/** Incomplete covers pending and canceled items, and finished items still waiting on pending work below. */
export function sortGroup(node: ItemNode): SortGroup {
	const {item, failedBelow, activeBelow, pendingBelow} = node;

	const hasError = item.status === 'failed_error' || failedBelow > 0;
	if (hasError) return SortGroup.error;

	const isRunning = item.status === 'active' || activeBelow > 0;
	if (isRunning) return SortGroup.running;

	const isFinished = item.status === 'completed' || item.status === 'skipped';
	if (isFinished && pendingBelow === 0) return SortGroup.completed;

	return SortGroup.incomplete;
}

function bySortGroup(left: ItemNode, right: ItemNode): number {
	return sortGroup(left) - sortGroup(right);
}

export function subtreeRecordIds(node: ItemNode): number[] {
	const ids = new Set<number>();
	const stack = [node];
	while (stack.length > 0) {
		const current = stack.pop()!;
		for (const record of current.item.record_ids) ids.add(record.record_id);
		stack.push(...current.children);
	}
	return [...ids];
}

interface TreeContext {
	liveStages: ReadonlyMap<number, string>;
	canImport: boolean;
	forceOpen: boolean;
	expanded: ReadonlySet<number>;
	toggle: (id: number) => void;
	retry: (item: DownloadSessionItem) => void;
	showRecords: (label: string, ids: number[]) => void;
}

function ItemTreeNode({node, context}: { node: ItemNode; context: TreeContext }) {
	const {item, children} = node;

	const status = itemBadge(node);
	const liveStage = item.status === 'active' ? context.liveStages.get(item.id) : undefined;
	const hasChildren = children.length > 0;
	const open = hasChildren && (context.forceOpen || context.expanded.has(item.id));
	const ownRecords = item.record_ids.length;
	const records = hasChildren ? subtreeRecordIds(node) : item.record_ids.map((record) => record.record_id);
	const title = itemTitle(item);

	return (
		<li className="process tree-node">
			<div className="process-heading">
                <span className="tree-title">
                    {hasChildren ? (
						<button type="button" className="tree-toggle" aria-expanded={open}
								aria-label={`${open ? 'Collapse' : 'Expand'} ${title}`}
								disabled={context.forceOpen} onClick={() => context.toggle(item.id)}>
							{open ? '▾' : '▸'}
						</button>
					) : <span className="tree-toggle" aria-hidden="true"/>}
					<strong className="truncate" title={title}>{title}</strong>
                </span>
				<Badge label={liveStage ?? status.label} tone={status.tone}/>
			</div>
			<div className="process-heading tree-indent">
				<Facts>{[
					`#${item.id}`,
					hasChildren && `${node.descendants.toLocaleString()} below`,
					node.activeBelow > 0 &&
                    <span className="badge" data-tone="active">{node.activeBelow} running below</span>,
					node.failedBelow > 0 &&
                    <span className="badge" data-tone="bad">{node.failedBelow} failed below</span>,
					ownRecords > 0 && `${ownRecords.toLocaleString()} ${ownRecords === 1 ? 'record' : 'records'}`,
					item.finished_at !== null && <Time seconds={item.finished_at} prefix="Finished"/>,
				]}</Facts>
				<span className="actions">
                    {records.length > 0 && (
						<button type="button" onClick={() => context.showRecords(`download item #${item.id}`, records)}>
							{hasChildren ? `Show ${records.length.toLocaleString()} records` : 'Show records'}
						</button>
					)}
					{RETRYABLE.has(item.status) && (
						<button type="button" disabled={!context.canImport}
								onClick={() => context.retry(item)}>Retry</button>
					)}
                </span>
			</div>
			{item.error_message && <p className="item-error tree-indent">{item.error_message}</p>}

			{open && (
				<ul className="process-list tree-children">
					{children.map((child) => <ItemTreeNode key={child.item.id} node={child} context={context}/>)}
				</ul>
			)}
		</li>
	);
}

function SessionItems({session, items, liveStages, canImport, onRetried, host}: {
	session: DownloadSessionStatus;
	items: DownloadSessionItem[];
	liveStages: ReadonlyMap<number, string>;
	canImport: boolean;
	onRetried: () => void;
	host: HostApi;
}) {
	const [filter, setFilter] = useState<StatusFilter>('all');
	const [expanded, setExpanded] = useState<ReadonlySet<number>>(new Set());

	const roots = useMemo(
		() => buildItemTree(items, filter === 'all' ? undefined : (item) => item.status === filter),
		[filter, items],
	);

	const parentIds = useMemo(
		() => new Set(items.flatMap((item) => (item.parent_id === null ? [] : [item.parent_id]))),
		[items],
	);

	const toggle = useCallback((id: number) => {
		setExpanded((current) => {
			const next = new Set(current);
			if (next.has(id)) next.delete(id);
			else next.add(id);
			return next;
		});
	}, []);

	const context: TreeContext = {
		liveStages,
		canImport,
		forceOpen: filter !== 'all',
		expanded,
		toggle,
		retry: (item) => {
			api.downloadSessions.retry(session.id, item.id)
			.then(onRetried)
			.catch((caught: unknown) => host.ui.toast(`Retry failed: ${errorText(caught)}`, {kind: 'error'}));
		},
		showRecords: (label, ids) => {
			host.results.set({ids: Int32Array.from(ids), queryMs: 0, query: [label]});
			host.selection.set([]);
		},
	};

	return (
		<section className="item-attempt">
			<div className="process-heading">
				<h3>Work items</h3>
				<span className="actions">
                    <button type="button" disabled={filter !== 'all' || parentIds.size === 0}
							onClick={() => setExpanded(new Set(parentIds))}>Expand all</button>
                    <button type="button" disabled={filter !== 'all' || expanded.size === 0}
							onClick={() => setExpanded(new Set())}>Collapse all</button>
                    <select value={filter} aria-label="Filter work items"
							onChange={(event) => setFilter(event.target.value as StatusFilter)}>
                        <option value="all">All ({items.length.toLocaleString()})</option>
						{Object.entries(ITEM_STATUS).map(([status, {label}]) => (
							<option key={status} value={status}>{label}</option>
						))}
                    </select>
                </span>
			</div>
			{roots.length === 0 && <p className="empty">No work items.</p>}
			<ul className="process-list">
				{roots.map((node) => <ItemTreeNode key={node.item.id} node={node} context={context}/>)}
			</ul>
		</section>
	);
}

function SessionErrors({session, refreshToken}: { session: DownloadSessionStatus; refreshToken: number }) {
	const [errors, setErrors] = useState<DownloadSessionError[] | null>(null);
	const [failure, setFailure] = useState<string | null>(null);

	useEffect(() => {
		const controller = new AbortController();
		api.downloadSessions.errors(session.id, controller.signal)
		.then((listed) => {
			setErrors(listed);
			setFailure(null);
		})
		.catch((caught: unknown) => {
			if (!controller.signal.aborted) setFailure(errorText(caught));
		});
		return () => controller.abort();
	}, [session.id, refreshToken]);

	return (
		<section className="item-attempt">
			<h3>Errors</h3>
			{failure && <p className="item-error">{failure}</p>}
			{errors?.length === 0 && <p className="empty">No failed work.</p>}
			<ul className="process-list">
				{errors?.map((entry) => (
					<li className="process" key={entry.id}>
						<strong className="truncate" title={entry.url ?? undefined}>
							{entry.url ?? `Item #${entry.id}`}
						</strong>
						{entry.error_message && <p className="item-error">{entry.error_message}</p>}
					</li>
				))}
			</ul>
		</section>
	);
}

function SessionDetail({session, active, queues, refreshToken, liveStages, generators, storage, onChanged, host}: {
	session: DownloadSessionStatus;
	active: boolean;
	queues: SessionQueueStats | undefined;
	refreshToken: number;
	liveStages: ReadonlyMap<number, string>;
	generators: DownloaderGenerator[];
	storage: ReturnType<typeof useImportStorage>;
	onChanged: () => void;
	host: HostApi;
}) {
	const [items, setItems] = useState<DownloadSessionItem[] | null>(null);
	const [error, setError] = useState<string | null>(null);
	const [showErrors, setShowErrors] = useState(false);

	useEffect(() => {
		const controller = new AbortController();
		api.downloadSessions.get(session.id, controller.signal)
		.then((details) => {
			setItems(details.items ?? []);
			setError(null);
		})
		.catch((caught: unknown) => {
			if (!controller.signal.aborted) setError(errorText(caught));
		});
		return () => controller.abort();
	}, [session.id, refreshToken]);

	async function rename() {
		const name = window.prompt('Session name:', session.name)?.trim();
		if (!name || name === session.name) return;
		try {
			await api.downloadSessions.rename(session.id, name);
			onChanged();
		} catch (caught) {
			host.ui.toast(`Rename failed: ${errorText(caught)}`, {kind: 'error'});
		}
	}

	async function remove() {
		if (!window.confirm(`Delete session "${session.name}"? Imported records are kept.`)) return;
		try {
			await api.downloadSessions.remove(session.id);
			onChanged();
		} catch (caught) {
			host.ui.toast(`Delete failed: ${errorText(caught)}`, {kind: 'error'});
		}
	}

	function showRecords() {
		const ids = sessionRecordIds(items ?? []);
		host.results.set({ids: Int32Array.from(ids), queryMs: 0, query: [`download session: ${session.name}`]});
		host.selection.set([]);
	}

	const recordCount = items ? sessionRecordIds(items).length : 0;

	return (
		<div className="item-history">
			<div className="field-row">
				<button type="button" disabled={recordCount === 0} onClick={showRecords}>
					Show {recordCount.toLocaleString()} records
				</button>
				<button type="button" onClick={() => void rename()}>Rename</button>
				<button type="button" disabled={active} onClick={() => void remove()}>Delete</button>
				<button type="button" aria-pressed={showErrors} onClick={() => setShowErrors((shown) => !shown)}>
					{showErrors ? 'Hide errors' : 'Show errors'}
				</button>
			</div>

			{!session.is_subscription && (
				<AddWork session={session} generators={generators} canImport={storage.canImport}
						 checkStorage={storage.check} onAdded={onChanged}/>
			)}
			<SessionQueues queues={queues}/>
			{showErrors && <SessionErrors session={session} refreshToken={refreshToken}/>}
			{error && <p className="item-error">{error}</p>}
			{items === null && !error && <p className="empty">Loading work items…</p>}
			{items !== null && (
				<SessionItems session={session} items={items} liveStages={liveStages} canImport={storage.canImport}
							  onRetried={onChanged} host={host}/>
			)}
		</div>
	);
}

function DownloadsPanel({host}: PanelProps) {
	const storage = useImportStorage(host);
	const [sessions, setSessions] = useState<DownloadSessionStatus[] | null>(null);
	const [showSubscriptions, setShowSubscriptions] = useState(true);
	const [generators, setGenerators] = useState<DownloaderGenerator[]>([]);
	const [openIds, setOpenIds] = useState<ReadonlySet<number>>(new Set());
	const [refreshTokens, setRefreshTokens] = useState<ReadonlyMap<number, number>>(new Map());
	const [liveStages, setLiveStages] = useState<ReadonlyMap<number, ReadonlyMap<number, string>>>(new Map());
	const [newName, setNewName] = useState('');
	const [error, setError] = useState<string | null>(null);
	const stats = useDownloaderStats();

	const refreshList = useCallback(async () => {
		try {
			setSessions(await api.downloadSessions.list(showSubscriptions));
			setError(null);
		} catch (caught) {
			setError(errorText(caught));
		}
	}, [showSubscriptions]);

	const refreshSession = useCallback((sessionId: number) => {
		setRefreshTokens((current) => new Map(current).set(sessionId, (current.get(sessionId) ?? 0) + 1));
	}, []);

	const scheduleList = useDebounced(() => void refreshList());
	const scheduleSession = useDebounced(refreshSession);

	useEffect(() => {
		void refreshList();
	}, [refreshList]);

	useEffect(() => {
		const controller = new AbortController();
		api.downloader.generators(controller.signal).then(setGenerators).catch(() => setGenerators([]));
		return () => controller.abort();
	}, []);

	useEffect(() => watchEvents({
		onOpen: () => scheduleList(0),
		onEvent: ({type, payload}) => {
			const sessionId = payload.session_id;
			const itemId = payload.item_id;
			if (typeof sessionId !== 'number' || typeof itemId !== 'number') return;

			const stage = LIVE_STAGES[type];
			const finished = type === 'item.finished';
			if (stage || finished) {
				setLiveStages((current) => {
					const stages = new Map(current.get(sessionId) ?? []);
					if (finished) stages.delete(itemId);
					else stages.set(itemId, stage!);
					return new Map(current).set(sessionId, stages);
				});
			}

			const changesCounts = type === 'item.started' || finished;
			if (changesCounts) {
				scheduleList(0);
				scheduleSession(sessionId);
			}
		},
	}, [EVENT_STREAMS.item]), [scheduleList, scheduleSession]);

	async function createSession(event: FormEvent) {
		event.preventDefault();
		try {
			const created = await api.downloadSessions.create(newName.trim() || undefined);
			setNewName('');
			setOpenIds((current) => new Set(current).add(created.id));
			await refreshList();
		} catch (caught) {
			host.ui.toast(`Could not create the session: ${errorText(caught)}`, {kind: 'error'});
		}
	}

	function toggle(sessionId: number, open: boolean) {
		setOpenIds((current) => {
			const next = new Set(current);
			if (open) next.add(sessionId);
			else next.delete(sessionId);
			return next;
		});
	}

	function changed(sessionId: number) {
		void refreshList();
		refreshSession(sessionId);
	}

	const liveSessions = stats?.sessions;
	const ordered = useMemo(() => orderSessions(sessions ?? [], liveSessions), [sessions, liveSessions]);
	const emptyStages = useMemo(() => new Map<number, string>(), []);

	return (
		<div className="panel-body downloads">
			<form className="field-row" onSubmit={(event) => void createSession(event)}>
				<input value={newName} placeholder="New session name" aria-label="New session name"
					   onChange={(event) => setNewName(event.target.value)}/>
				<button type="submit">Create session</button>
				<label className="check">
					<input type="checkbox" checked={showSubscriptions}
						   onChange={(event) => setShowSubscriptions(event.target.checked)}/>
					Subscription sessions
				</label>
			</form>
			<ImportStorageNotice storage={storage}/>
			<DownloaderRuntime stats={stats}/>
			{error && <p className="item-error">{error}</p>}
			{sessions === null && !error && <p className="empty">Loading sessions…</p>}
			{sessions?.length === 0 && <p className="empty">No download sessions.</p>}

			<ul className="process-list">
				{ordered.map(({session, active, status}) => {
					const open = openIds.has(session.id);
					return (
						<li className="event" key={session.id}>
							<details open={open} onToggle={(event) => toggle(session.id, event.currentTarget.open)}>
								<summary>
                                    <span className="summary-title">
                                        <strong>{session.name}</strong>
										<Badge label={status.label} tone={status.tone}/>
										{session.is_subscription && <Badge label="Subscription" tone="neutral"/>}
                                    </span>
									<Facts>{[`#${session.id}`, ...sessionCounts(session)]}</Facts>
								</summary>
								{open && (
									<SessionDetail
										session={session}
										active={active}
										queues={liveSessions?.get(session.id)}
										refreshToken={refreshTokens.get(session.id) ?? 0}
										liveStages={liveStages.get(session.id) ?? emptyStages}
										generators={generators}
										storage={storage}
										onChanged={() => changed(session.id)}
										host={host}
									/>
								)}
							</details>
						</li>
					);
				})}
			</ul>
		</div>
	);
}

export const downloadsPanel = {
	type: 'downloads',
	title: 'Downloads',
	description: 'Download sessions: queue URLs and generators, follow progress, and retry failures.',
	component: DownloadsPanel,
	configVersion: 1,
	singleton: true,
} as const;
