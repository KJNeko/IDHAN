import {type FormEvent, useCallback, useEffect, useMemo, useRef, useState} from 'react';
import {create} from 'zustand';
import {api, ApiError, EVENT_STREAMS, watchEvents} from '../../api/client';
import type {
	DownloaderGenerator,
	DownloadSessionItem,
	DownloadSessionStatus,
	DownloadSessionWork,
	GeneratorParameters,
	SubscriptionGroup,
} from '../../api/types';
import type {HostApi, PanelProps} from '../../host/types';
import {useLayoutStore} from '../../layout/store';
import {DownloaderRuntime, type SessionQueueStats, SessionQueues, useDownloaderStats} from './downloaderStats';
import {Badge, errorText, Facts} from './downloaderUi';
import {
	defaultParameters,
	formatParameters,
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

const useDownloadTarget = create<{ target: { id: number; filter: StatusFilter } | null }>(() => ({target: null}));

export interface SessionSubscription {
	groupName: string;
	generator: string;
	parameters: GeneratorParameters;
}

export function subscriptionsBySession(groups: readonly SubscriptionGroup[]): Map<number, SessionSubscription> {
	const bySession = new Map<number, SessionSubscription>();
	for (const group of groups) {
		for (const item of group.items) {
			if (item.session_id === null) continue;
			bySession.set(item.session_id, {
				groupName: group.name,
				generator: group.generator,
				parameters: item.parameters
			});
		}
	}
	return bySession;
}

/** Subscription sessions are named after the subscription's parameters, not the generated session name. */
export function sessionHeading(
	session: DownloadSessionStatus,
	subscription: SessionSubscription | undefined,
	generators: readonly DownloaderGenerator[],
): { title: string; facts: string[] } {
	if (!subscription) return {title: session.name, facts: []};

	const generator = generators.find((entry) => entry.key === subscription.generator);
	const title = formatParameters(subscription.parameters, generator?.parameters) || 'Default settings';
	const source = generator ? generatorLabel(generator) : subscription.generator;
	return {title, facts: [subscription.groupName, source]};
}

export function openSubscriptionDownloads(id: number, failedOnly: boolean) {
	const panel = useLayoutStore.getState().addPanel('downloads');
	if (panel) useDownloadTarget.setState({target: {id, filter: failedOnly ? 'failed_error' : 'all'}});
}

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

function AddWork({session, generators, storage, onAdded, onCreated}: {
	session?: DownloadSessionStatus;
	generators: DownloaderGenerator[];
	storage: ReturnType<typeof useImportStorage>;
	onAdded: (id: number) => void;
	onCreated?: (id: number) => void;
}) {
	const [urls, setUrls] = useState('');
	const [name, setName] = useState('');
	const [created, setCreated] = useState<{ id: number; name: string } | null>(null);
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

	async function submit(work?: DownloadSessionWork) {
		setBusy(true);
		setError(null);
		try {
			if (work && !await storage.check()) return;
			const sessionName = name.trim();
			let id = session?.id ?? (created?.name === sessionName ? created.id : undefined);
			if (id === undefined) {
				({id} = await api.downloadSessions.create(sessionName || undefined));
				setCreated({id, name: sessionName});
				onCreated?.(id);
			}
			if (work) await api.downloadSessions.add(id, work);
			if (work?.urls) setUrls('');
			setCreated(null);
			setName('');
			onAdded(id);
		} catch (caught) {
			if (!session && caught instanceof ApiError && caught.status === 404) setCreated(null);
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	function submitUrls(event: FormEvent) {
		event.preventDefault();
		const list = parseNewlineUrlList(urls);
		if (list.length > 0) void submit({urls: list});
	}

	function submitGenerator(event: FormEvent) {
		event.preventDefault();
		if (!generator) return;
		try {
			const params = parseParameters(generator.parameters, values);
			const request = {parser: generator.parser, generator: generator.generator, site_id: site || null, params};
			void submit({generators: [request]});
		} catch (caught) {
			setError(errorText(caught));
		}
	}

	const disabled = busy || !storage.canImport;

	return (
		<section className="download-entry stack">
			<h3>{session ? 'Add downloads' : 'New download'}</h3>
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
					{!session && <input value={name} placeholder="Session name (optional)"
                                        aria-label="Session name (optional)" disabled={busy}
                                        onChange={(event) => setName(event.target.value)}/>}
					<button type="submit" disabled={disabled || parseNewlineUrlList(urls).length === 0}>
						Download URLs
					</button>
					{!session && !created && <button type="button" disabled={busy} onClick={() => void submit()}>
                        Create empty session
                    </button>}
				</div>
			</form>

			{generators.length > 0 && (
				<details>
					<summary>Download by search</summary>
					<form className="stack" onSubmit={submitGenerator}>
						<div className="field-row">
							<select value={generatorKey} aria-label="Download source" disabled={disabled}
									onChange={(event) => chooseGenerator(event.target.value)}>
								<option value="">Choose a source…</option>
								{generators.map((entry) => (
									<option key={entry.key} value={entry.key}>{generatorLabel(entry)}</option>
								))}
							</select>
							{generator && generator.sites.length > 1 && (
								<select value={site} aria-label="Site" disabled={disabled}
										onChange={(event) => setSite(event.target.value)}>
									<option value="">Choose a site…</option>
									{generator.sites.map((entry) => <option key={entry} value={entry}>{entry}</option>)}
								</select>
							)}
						</div>
						{generator && (
							<>
								<GeneratorParameterFields parameters={generator.parameters} values={values}
														  disabled={disabled} onChange={setValues}/>
								<div className="field-row">
									<button type="submit" disabled={disabled || (generator.sites.length > 1 && !site)}>
										Start download
									</button>
								</div>
							</>
						)}
					</form>
				</details>
			)}
			{error && <p className="item-error" role="alert">{error}</p>}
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
	selectedId: number | null;
	toggle: (id: number) => void;
	select: (node: ItemNode) => void;
	retry: (item: DownloadSessionItem) => void;
}

export function shortUrl(url: string): string {
	try {
		const parsed = new URL(url);
		return `${parsed.host}${parsed.pathname}${parsed.search}${parsed.hash}`;
	} catch {
		return url;
	}
}

function openDownloadUrl(url: string) {
	window.open(url, '_blank', 'noopener,noreferrer');
}

/** One line per item; click shows the records below it, ctrl-click or double-click opens the URL. */
function ItemTreeRow({node, depth, context}: { node: ItemNode; depth: number; context: TreeContext }) {
	const {item, children} = node;

	const status = itemBadge(node);
	const liveStage = item.status === 'active' ? context.liveStages.get(item.id) : undefined;
	const hasChildren = children.length > 0;
	const open = hasChildren && (context.forceOpen || context.expanded.has(item.id));
	const records = subtreeRecordIds(node);
	const title = itemTitle(item);
	const indent = {paddingInlineStart: `${0.35 + depth * 0.85}rem`};
	const selected = context.selectedId === item.id;

	return (
		<>
			<li className={`download-tree-row${selected ? ' is-selected' : ''}`} data-tone={status.tone} style={indent}>
				<button type="button" className="download-tree-twisty" disabled={!hasChildren || context.forceOpen}
						aria-expanded={hasChildren ? open : undefined}
						aria-label={`${open ? 'Collapse' : 'Expand'} ${title}`}
						onClick={() => context.toggle(item.id)}>
					{hasChildren ? (open ? '▾' : '▸') : '·'}
				</button>
				<button type="button" className="download-tree-url" title={title}
						onClick={(event) => {
							if (event.ctrlKey && item.url) {
								openDownloadUrl(item.url);
								return;
							}
							context.select(node);
						}}
						onDoubleClick={() => item.url && openDownloadUrl(item.url)}>
					{item.url ? shortUrl(item.url) : title}
				</button>
				{hasChildren && <span className="download-tree-count">{node.descendants.toLocaleString()} below</span>}
				{records.length > 0 && <span className="download-tree-record">
					{records.length === 1 ? `#${records[0]}` : `${records.length.toLocaleString()} records`}
                </span>}
				<span className="download-tree-state">{liveStage ?? status.label}</span>
				{RETRYABLE.has(item.status) && (
					<button type="button" className="download-tree-retry" disabled={!context.canImport}
							onClick={() => context.retry(item)}>Retry</button>
				)}
			</li>
			{item.error_message && (
				<li className="download-tree-detail" style={{paddingInlineStart: `${1.7 + depth * 0.85}rem`}}>
					<pre className="download-tree-error">{item.error_message}</pre>
				</li>
			)}
			{open && children.map((child) => (
				<ItemTreeRow key={child.item.id} node={child} depth={depth + 1} context={context}/>
			))}
		</>
	);
}

function SessionItems({session, items, liveStages, canImport, onRetried, host, initialFilter}: {
	session: DownloadSessionStatus;
	items: DownloadSessionItem[];
	liveStages: ReadonlyMap<number, string>;
	canImport: boolean;
	onRetried: () => void;
	host: HostApi;
	initialFilter: StatusFilter;
}) {
	const [filter, setFilter] = useState(initialFilter);
	const [expanded, setExpanded] = useState<ReadonlySet<number>>(new Set());
	const [selectedId, setSelectedId] = useState<number | null>(null);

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
		selectedId,
		toggle,
		select: (node) => {
			setSelectedId(node.item.id);
			const label = node.item.url ? `download: ${shortUrl(node.item.url)}` : `download item #${node.item.id}`;
			host.results.set({ids: Int32Array.from(subtreeRecordIds(node)), queryMs: 0, query: [label]});
			host.selection.set([]);
		},
		retry: (item) => {
			api.downloadSessions.retry(session.id, item.id)
			.then(onRetried)
			.catch((caught: unknown) => host.ui.toast(`Retry failed: ${errorText(caught)}`, {kind: 'error'}));
		},
	};

	return (
		<section className="item-attempt">
			<div className="process-heading">
				<h3>Download items</h3>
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
			{roots.length === 0 && <p className="empty">
				{filter === 'all' ? 'No download items yet.' : 'No download items match this filter.'}
            </p>}
			<ul className="download-tree">
				{roots.map((node) => <ItemTreeRow key={node.item.id} node={node} depth={0} context={context}/>)}
			</ul>
		</section>
	);
}

function SessionDetail({
	                       session, active, queues, refreshToken, liveStages, generators, storage, onChanged, host,
						   filterRequest
                       }: {
	session: DownloadSessionStatus;
	active: boolean;
	queues: SessionQueueStats | undefined;
	refreshToken: number;
	liveStages: ReadonlyMap<number, string>;
	generators: DownloaderGenerator[];
	storage: ReturnType<typeof useImportStorage>;
	onChanged: () => void;
	host: HostApi;
	filterRequest?: { filter: StatusFilter; version: number };
}) {
	const [items, setItems] = useState<DownloadSessionItem[] | null>(null);
	const [error, setError] = useState<string | null>(null);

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
			</div>

			{error && <p className="item-error">{error}</p>}
			{items === null && !error && <p className="empty">Loading download items…</p>}
			{items !== null && (
				<SessionItems key={filterRequest?.version ?? 0} initialFilter={filterRequest?.filter ?? 'all'}
							  session={session} items={items} liveStages={liveStages} canImport={storage.canImport}
							  onRetried={onChanged} host={host}/>
			)}
			{!session.is_subscription && <details>
                <summary>Add to this session</summary>
                <AddWork session={session} generators={generators} storage={storage} onAdded={onChanged}/>
            </details>}
			{queues && <details>
                <summary>Queue details</summary>
                <SessionQueues queues={queues}/>
            </details>}
		</div>
	);
}

function RetryFailedButton({sessionId, onChanged, host}: {
	sessionId: number;
	onChanged: () => void;
	host: HostApi;
}) {
	const [busy, setBusy] = useState(false);

	async function retryFailed() {
		setBusy(true);
		try {
			const {queued} = await api.downloadSessions.retryFailed(sessionId);
			if (queued === 0) {
				host.ui.toast('No failed items to retry.');
			} else {
				host.ui.toast(`Queued ${queued.toLocaleString()} failed ${queued === 1 ? 'item' : 'items'} for retry.`,
					{kind: 'success'});
			}
		} catch (caught) {
			host.ui.toast(`Retry failed: ${errorText(caught)}`, {kind: 'error'});
		} finally {
			setBusy(false);
			onChanged();
		}
	}

	return (
		<button type="button" disabled={busy} onClick={(event) => {
			event.preventDefault();
			event.stopPropagation();
			void retryFailed();
		}}>
			{busy ? 'Queueing retries…' : 'Retry all failed'}
		</button>
	);
}

function DownloadsPanel({host}: PanelProps) {
	const storage = useImportStorage(host);
	const [sessions, setSessions] = useState<DownloadSessionStatus[] | null>(null);
	const [showSubscriptions, setShowSubscriptions] = useState(true);
	const [generators, setGenerators] = useState<DownloaderGenerator[]>([]);
	const [subscriptions, setSubscriptions] = useState<ReadonlyMap<number, SessionSubscription>>(new Map());
	const [openIds, setOpenIds] = useState<ReadonlySet<number>>(new Set());
	const target = useDownloadTarget((state) => state.target);
	const [filterRequest, setFilterRequest] = useState<{
		id: number;
		filter: StatusFilter;
		version: number
	} | null>(null);
	const targetRow = useRef<HTMLLIElement>(null);
	const latestList = useRef<AbortController | null>(null);
	const [refreshTokens, setRefreshTokens] = useState<ReadonlyMap<number, number>>(new Map());
	const [liveStages, setLiveStages] = useState<ReadonlyMap<number, ReadonlyMap<number, string>>>(new Map());
	const [error, setError] = useState<string | null>(null);
	const stats = useDownloaderStats();

	const refreshList = useCallback(async () => {
		latestList.current?.abort();
		const request = new AbortController();
		latestList.current = request;
		try {
			const listed = await api.downloadSessions.list(showSubscriptions, request.signal);
			if (request.signal.aborted) return;
			setSessions(listed);
			setError(null);
		} catch (caught) {
			if (!request.signal.aborted) setError(errorText(caught));
		}
	}, [showSubscriptions]);

	const refreshSession = useCallback((sessionId: number) => {
		setRefreshTokens((current) => new Map(current).set(sessionId, (current.get(sessionId) ?? 0) + 1));
	}, []);

	const scheduleList = useDebounced(() => void refreshList());
	const scheduleSession = useDebounced(refreshSession);

	useEffect(() => {
		void refreshList();
		return () => latestList.current?.abort();
	}, [refreshList]);

	useEffect(() => {
		if (!target) return;
		useDownloadTarget.setState({target: null});
		setShowSubscriptions(true);
		setOpenIds((current) => new Set(current).add(target.id));
		setFilterRequest((current) => ({...target, version: (current?.version ?? 0) + 1}));
		if (showSubscriptions) void refreshList();
	}, [target, showSubscriptions, refreshList]);

	const targetPresent = filterRequest !== null && sessions?.some((session) => session.id === filterRequest.id);
	useEffect(() => {
		if (targetPresent) targetRow.current?.scrollIntoView?.({block: 'nearest'});
	}, [filterRequest, targetPresent]);

	useEffect(() => {
		const controller = new AbortController();
		api.downloader.generators(controller.signal).then(setGenerators).catch(() => setGenerators([]));
		return () => controller.abort();
	}, []);

	const unmatchedSubscriptionSessions = (sessions ?? [])
	.filter((session) => session.is_subscription && !subscriptions.has(session.id))
	.map((session) => session.id)
	.join(',');
	useEffect(() => {
		if (!unmatchedSubscriptionSessions) return;

		const controller = new AbortController();
		api.subscriptions.list(controller.signal)
		.then((groups) => setSubscriptions(subscriptionsBySession(groups)))
		.catch(() => undefined);
		return () => controller.abort();
	}, [unmatchedSubscriptionSessions]);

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
			<ImportStorageNotice storage={storage}/>
			<AddWork generators={generators} storage={storage} onAdded={changed}
					 onCreated={(id) => {
						 setOpenIds((current) => new Set(current).add(id));
						 changed(id);
					 }}/>
			<div className="process-heading">
				<h3>Download sessions</h3>
				<label className="check">
					<input type="checkbox" checked={showSubscriptions}
						   onChange={(event) => setShowSubscriptions(event.target.checked)}/>
					Subscription sessions
				</label>
			</div>
			{error && <p className="item-error">{error}</p>}
			{sessions === null && !error && <p className="empty">Loading sessions…</p>}
			{sessions?.length === 0 && <p className="empty">No download sessions.</p>}
			<details className="event">
				<summary>Downloader diagnostics</summary>
				<DownloaderRuntime stats={stats}/>
			</details>

			<ul className="process-list">
				{ordered.map(({session, active, status}) => {
					const open = openIds.has(session.id);
					const heading = sessionHeading(session, subscriptions.get(session.id), generators);
					return (
						<li className="event" key={session.id}
						    ref={filterRequest?.id === session.id ? targetRow : undefined}>
							<details open={open} onToggle={(event) => toggle(session.id, event.currentTarget.open)}>
								<summary>
                                    <span className="summary-title">
                                        <strong title={session.name}>{heading.title}</strong>
										<Badge label={status.label} tone={status.tone}/>
										{session.is_subscription && <Badge label="Subscription" tone="neutral"/>}
										{session.failed > 0 && (
											<RetryFailedButton sessionId={session.id}
		                                                       onChanged={() => changed(session.id)}
															   host={host}/>
										)}
                                    </span>
									<Facts>{[`#${session.id}`, ...heading.facts, ...sessionCounts(session)]}</Facts>
								</summary>
								{open && (
									<SessionDetail
										session={session}
										active={active}
										queues={liveSessions?.get(session.id)}
										refreshToken={refreshTokens.get(session.id) ?? 0}
										filterRequest={filterRequest?.id === session.id ? filterRequest : undefined}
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
