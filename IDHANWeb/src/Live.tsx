import {useCallback, useEffect, useLayoutEffect, useMemo, useState, useSyncExternalStore} from 'react';
import type {DownloadSessionState, EventStore, LogEntry, LogLevel, SessionItem, StateEventName} from '@idhan/client';
import {Action, message, Status, useArchive} from './ui';
import './Live.css';

function StreamNotice() {
	const {
		client: {event_stream: stream},
	} = useArchive();
	const [auth, setAuth] = useState(stream.auth_info);
	const [offline, setOffline] = useState(!navigator.onLine);
	const [slow, setSlow] = useState(false);
	useEffect(() => {
		const update = () => setOffline(!navigator.onLine);
		window.addEventListener('offline', update);
		window.addEventListener('online', update);
		const unsubscribe = stream.events.on('auth', setAuth);
		setAuth(stream.auth_info);
		const timer = window.setTimeout(() => setSlow(true), 8000);
		return () => {
			unsubscribe();
			window.clearTimeout(timer);
			window.removeEventListener('offline', update);
			window.removeEventListener('online', update);
		};
	}, [stream]);
	if (offline) return <p role="alert">Offline. Displayed activity may be out of date.</p>;
	if (!auth)
		return (
			<p role="status">
				{slow ? 'Waiting for the event stream. Check the server connection.' : 'Connecting to event stream…'}
			</p>
		);
	if (!auth.authed)
		return <p role="alert">Live updates unavailable. The server rejected this API key for events.</p>;
	return null;
}

export function useWatch<T extends StateEventName>(store: EventStore<T>, watch: (enabled: boolean) => Promise<void>) {
	const [error, setError] = useState('');
	useSyncExternalStore(
		useCallback((notify: () => void) => store.onChange(notify), [store]),
		() => store.version,
	);
	useEffect(() => {
		let stopped = false;
		setError('');
		watch(true).catch((e) => {
			if (!stopped) setError(message(e));
		});
		return () => {
			stopped = true;
			watch(false).catch((e) => console.warn('Could not release event watch', e));
		};
	}, [watch]);
	return error;
}

interface DownloadNode {
	item: SessionItem;
	children: DownloadNode[];
}

function downloadTree(items: DownloadSessionState['items'], filter: string) {
	const matches = Object.values(items).filter(item => {
		if (filter === 'unresolved') return item.status === 'failed_error' && !item.error_silenced;
		if (filter === 'silenced') return item.status === 'failed_error' && item.error_silenced;
		return !filter || item.status === filter;
	});

	// Keep the route to each match, even when a parent has a different status.
	const nodes = new Map<number, DownloadNode>();
	for (const match of matches) {
		let item: SessionItem | undefined = match;
		while (item && !nodes.has(item.id)) {
			nodes.set(item.id, {item, children: []});
			item = item.parent_id == null ? undefined : items[item.parent_id];
		}
	}

	const roots: DownloadNode[] = [];
	for (const node of Array.from(nodes.values()).sort((a, b) => b.item.id - a.item.id)) {
		const parent = node.item.parent_id == null ? undefined : nodes.get(node.item.parent_id);
		if (parent) parent.children.push(node);
		else roots.push(node);
	}
	return {roots, count: matches.length};
}

function SessionItems({session}: { session: DownloadSessionState }) {
	const {client, open} = useArchive();
	const {sessions} = client;
	const {id, is_subscription, progress} = session;
	const [filter, setFilter] = useState('');
	const [notice, setNotice] = useState('');
	const error = useWatch(
		sessions,
		useCallback(
			async (enabled) => {
				await Promise.all([
					sessions.watchItems(id, enabled),
					is_subscription && sessions.watchProgress(id, enabled),
				]);
			},
			[sessions, id, is_subscription],
		),
	);
	const {roots, count} = downloadTree(session.items, filter);

	function renderItem({item, children}: DownloadNode): React.ReactNode {
		const failed = item.status === 'failed_error';
		const unavailable = item.status === 'unavailable';
		const unparsable = item.status === 'skipped_unparsable';
		const status = failed ? (item.error_silenced ? 'Silenced' : 'Unresolved') : unparsable ? 'skipped (no parser)' : item.status;
		return (
			<li key={item.id}>
				<div className="download-item">
					<small>#{item.id}</small>
					<div className="session-text">
						{item.url ?? (item.generator_invocation && Object.entries(item.generator_invocation).map(([key, value]) => (
							<span
								key={key}><small>{key} </small>{typeof value === 'object' ? JSON.stringify(value) : String(value)} </span>
						)))}
						{item.unavailable_reason && <div>{item.unavailable_reason}</div>}
						{item.error_message &&
                            <div className={item.error_silenced ? undefined : 'failed'}>{item.error_message}</div>}
					</div>
					<div className="row">
						<span className={failed && !item.error_silenced ? 'failed' : undefined}>{status}</span>
						{(failed || unavailable) && item.finished_at != null &&
                            <small>{new Date(item.finished_at * 1000).toLocaleString()}</small>}
						{(failed || unparsable || unavailable) && (
							<Action label={'Retry item #' + item.id} run={async () => {
								await client.retryDownloadItem(id, item.id);
								setNotice(`Retry requested for item #${item.id}`);
							}}>Retry</Action>
						)}
						{failed && item.error_silenced != null && (
							<Action run={async () => {
								const silence = !item.error_silenced;
								await client.setDownloadErrorSilenced(id, item.id, silence);
								setNotice(`Item #${item.id} ${silence ? 'silenced' : 'unsilenced'} for all users.`);
							}}>
								{item.error_silenced ? 'Unsilence' : 'Silence'}
							</Action>
						)}
						{Object.entries(item.records ?? {}).map(([key, record]) => (
							<button key={key} onClick={() => open(Number(key))}>
								#{key}{record.existing ? ' · existing' : ''}
							</button>
						))}
					</div>
				</div>
				{children.length > 0 && <ul>{children.map(renderItem)}</ul>}
			</li>
		);
	}

	return (
		<div className="session-items">
			<div className="row">
				<select aria-label="Item status" value={filter} onChange={e => setFilter(e.target.value)}>
					<option value="">All items</option>
					<option value="unresolved">Unresolved errors</option>
					<option value="silenced">Silenced errors</option>
					{['active', 'pending', 'completed', 'unavailable', 'failed_error', 'skipped', 'skipped_unparsable', 'canceled'].map((s) => (
						<option value={s} key={s}>
							{s === 'failed_error' ? 'All failures' : s === 'skipped_unparsable' ? 'skipped (no parser)' : s}
						</option>
					))}
				</select>
				<small>{count.toLocaleString()} {filter ? 'matches with parents' : 'items'}</small>
				{progress && (
					<small>
						Run #{progress.run_id} · {progress.done} / {progress.total} · {progress.failed} failed
					</small>
				)}
			</div>
			{notice && <small role="status">{notice}</small>}
			<Status error={error} empty={!count && 'No matching items'}/>
			{count > 0 && (
				<ul className="download-tree" aria-label={'Items for session ' + id}>
					{roots.map(renderItem)}
				</ul>
			)}
		</div>
	);
}

const statuses = ['pending', 'running', 'completed', 'unresolved', 'silenced', 'canceled', 'skipped', 'unavailable'] as const;

function Session({session, name}: { session: DownloadSessionState; name: string }) {
	const {client, downloadSessionId} = useArchive();
	const [notice, setNotice] = useState('');
	const [expanded, toggle] = useState(downloadSessionId === session.id);
	const {id, counts, active, is_subscription} = session;
	const canDelete = is_subscription === false && active === false && counts?.pending === 0 && counts.running === 0;
	const unresolved = counts?.unresolved ?? counts?.failed ?? 0;
	const unavailable = counts?.unavailable ?? 0;
	const totals = counts && {...counts, unavailable, unresolved, silenced: counts.failed - unresolved};
	const finished = counts ? counts.completed + counts.failed + counts.canceled + counts.skipped + unavailable : 0;
	const total = finished + (counts?.pending ?? 0) + (counts?.running ?? 0);
	return (
		<>
			<tr>
				<td>
					<button
						aria-expanded={expanded}
						aria-label={'Session ' + id + ' items'}
						onClick={() => toggle(!expanded)}
					>
						{expanded ? '−' : '+'} {id}
					</button>
				</td>
				<td className="session-text">
					<div className="row">
						<span>{name}</span>
						{counts && counts.failed > 0 && (
							<Action label={`Retry failed items in session #${id}`} run={async () => {
								const silenced = counts.failed - unresolved;
								if (silenced && !confirm(`Retry all ${counts.failed} failures in session #${id}, including ${silenced} silenced?`)) return;
								const {queued} = await client.retryFailedDownloads(id);
								setNotice(`Queued ${queued.toLocaleString()} for retry`);
							}}>Retry failed ({counts.failed.toLocaleString()})</Action>
						)}
						{canDelete && (
							<Action className="session-delete" label={`Delete session #${id}`} run={async () => {
								if (!confirm(`Delete download session #${id} (${name}) and its history?\nImported records will be kept.`)) return;
								await client.deleteDownloadSession(id);
							}}>Delete session</Action>
						)}
						{notice && <small role="status">{notice}</small>}
					</div>
				</td>
				<td>{is_subscription ? 'Subscription' : 'Download'}</td>
				<td className={active ? 'running' : ''}>{active ? 'Active' : 'Idle'}</td>
				<td className="session-number">{total ? Math.floor((finished * 100) / total) + '%' : '—'}</td>
				{statuses.map((label) => (
					<td className={'session-number ' + (totals?.[label] ? label : '')} key={label}>
						{totals?.[label].toLocaleString() ?? '—'}
					</td>
				))}
			</tr>
			{expanded && (
				<tr>
					<td colSpan={5 + statuses.length}>
						<SessionItems session={session}/>
					</td>
				</tr>
			)}
		</>
	);
}

export function Downloads() {
	const {
		client: {sessions, subscriptions},
		downloadSessionId,
		openDownloads,
	} = useArchive();
	const error = useWatch(
		sessions,
		useCallback((enabled) => sessions.watchList(enabled), [sessions]),
	);
	const groupError = useWatch(subscriptions, useCallback(
		enabled => subscriptions.watchGroup(undefined, enabled), [subscriptions],
	));
	const subscriptionNames = useMemo(() => {
		const names = new Map<number, string>();
		for (const group of Object.values(subscriptions.groups)) {
			if (!group.settings) continue;
			for (const job of Object.values(group.subscriptions)) {
				if (job.session_id == null) continue;
				const parameters = Object.entries(job.parameters).map(([key, value]) => `${key}=${value}`);
				names.set(job.session_id, [group.settings.name, `Subscription #${job.id}`, ...parameters].join(' · '));
			}
		}
		return names;
	}, [subscriptions, subscriptions.version]);

	function sessionName(session: DownloadSessionState) {
		const label = session.is_subscription && subscriptionNames.get(session.id);
		if (!label) return session.name || 'Untitled';
		if (!session.name || /^Subscription #\d+ \/ [\da-f-]{36}$/i.test(session.name)) return label;
		return `${session.name} · ${label}`;
	}

	const [term, edit] = useState('');
	const [filter, choose] = useState('');
	const list = Object.values(sessions.sessions)
	.filter((s) => {
		if (downloadSessionId != null) return s.id === downloadSessionId;
		if (
			(filter === 'active' && !s.active) ||
			(filter === 'failed' && !(s.counts?.unresolved ?? s.counts?.failed)) ||
			(filter === 'silenced' && (s.counts?.unresolved == null || s.counts.unresolved === s.counts.failed)) ||
			(filter === 'subscription' && !s.is_subscription)
		)
			return false;
		return [sessionName(s), s.name, s.id].join(' ').toLowerCase().includes(term.trim().toLowerCase());
	})
	.sort((a, b) => Number(!!b.active) - Number(!!a.active) || b.id - a.id);
	return (
		<>
			<StreamNotice/>
			{groupError && <p role="alert">Subscription names unavailable. {groupError}</p>}
			{downloadSessionId != null ? (
				<div className="row">
					<strong>Download session #{downloadSessionId}</strong>
					<button onClick={() => openDownloads()}>Show all sessions</button>
				</div>
			) : (
				<div className="row">
					<input
						type="search"
						placeholder="Find session, group, ID or parameter"
						value={term}
						onChange={(e) => edit(e.target.value)}
					/>
					<select aria-label="Download sessions" value={filter} onChange={(e) => choose(e.target.value)}>
						<option value="">All sessions</option>
						<option value="active">Active</option>
						<option value="failed">With unresolved errors</option>
						<option value="silenced">With silenced errors</option>
						<option value="subscription">Subscriptions</option>
					</select>
				</div>
			)}
			<Status
				error={error}
				empty={!list.length && (filter || term ? 'No matching sessions' : 'No download sessions to display')}
			/>
			{list.length > 0 && (
				<section className="session-table">
					<table aria-label="Download sessions">
						<thead>
						<tr>
							<th>ID</th>
							<th>Session</th>
							<th>Type</th>
							<th>State</th>
							<th className="session-number">Progress</th>
							{statuses.map((status) => (
								<th key={status} className="session-number">
									{status[0]?.toUpperCase() + status.slice(1)}
								</th>
							))}
						</tr>
						</thead>
						<tbody>
						{list.map((s) => (
							<Session session={s} name={sessionName(s)} key={s.id}/>
						))}
						</tbody>
					</table>
				</section>
			)}
		</>
	);
}

const levels: LogLevel[] = ['trace', 'debug', 'info', 'warning', 'error', 'critical'];
const logLimit = 500;

function Logs() {
	const {
		client: {log},
	} = useArchive();
	const [level, choose] = useState<LogLevel>('info');
	const [term, edit] = useState('');
	const [paused, pause] = useState(false);
	const [entries, setEntries] = useState<LogEntry[]>([]);
	const [error, setError] = useState('');
	// Release the logger before the owning client's passive cleanup closes its stream.
	useLayoutEffect(() => {
		if (paused) return;
		const pending: LogEntry[] = [];
		const off = log.onLog((entry) => {
			pending.push(entry);
			if (pending.length > logLimit) pending.shift();
		});
		const timer = window.setInterval(() => {
			if (!pending.length) return;
			const batch = pending.splice(0).reverse();
			setEntries((previous) => batch.concat(previous).slice(0, logLimit));
		}, 200);
		setError('');
		try {
			log.subscribe(level);
		} catch (e) {
			setError(message(e));
		}
		return () => {
			off();
			window.clearInterval(timer);
			try {
				log.unsubscribe();
			} catch (e) {
				console.warn('Could not release log subscription', e);
			}
		};
	}, [log, level, paused]);
	const results = entries.filter(
		(entry) =>
			levels.indexOf(entry.level) >= levels.indexOf(level) &&
			entry.message.toLowerCase().includes(term.toLowerCase()),
	);
	return (
		<section className="server-log">
			<div className="row">
				<b>Server log</b>
				<input type="search" placeholder="Filter messages" value={term} onChange={(e) => edit(e.target.value)}/>
				<select aria-label="Minimum log level" value={level}
				        onChange={(e) => choose(e.target.value as LogLevel)}>
					{levels.map((l) => (
						<option key={l} value={l}>
							{l} and higher
						</option>
					))}
				</select>
				<button onClick={() => pause(!paused)}>{paused ? 'Resume' : 'Pause'}</button>
				<button onClick={() => setEntries([])}>Clear</button>
				<small>
					{results.length} shown · last {logLimit} messages
				</small>
			</div>
			<Status
				error={error}
				empty={
					!results.length &&
					(paused ? 'Log paused' : entries.length ? 'No matching messages' : 'Waiting for messages…')
				}
			/>
			{results.length > 0 && (
				<div className="log-table">
					<table>
						<thead>
						<tr>
							<th>Time</th>
							<th>Level</th>
							<th>Thread</th>
							<th>Message</th>
						</tr>
						</thead>
						<tbody>
						{results.map(({time, thread, level, message}, i) => (
							<tr key={time + ':' + i}>
								<td title={new Date(Number(time) / 1000).toLocaleString()}>
									{new Date(Number(time) / 1000).toTimeString().slice(0, 8)}.{time.slice(-6, -3)}
								</td>
								<td className={level}>{level}</td>
								<td>{thread}</td>
								<td>{message}</td>
							</tr>
						))}
						</tbody>
					</table>
				</div>
			)}
		</section>
	);
}

export function Activity() {
	const {
		client: {workers},
	} = useArchive();
	const error = useWatch(
		workers,
		useCallback((enabled) => workers.watch(enabled), [workers]),
	);
	const stats = workers.stats;
	return (
		<>
			<StreamNotice/>
			<div className="row worker-stats">
				<b>Workers</b>
				{stats && (
					<>
						{Object.entries(stats.runtime).map(([label, value]) => (
							<span key={label}>
								{label.replaceAll('_', ' ')} <b>{value.toLocaleString()}</b>
							</span>
						))}
						<small>Updated {new Date(stats.observed_at_ms).toLocaleString()}</small>
					</>
				)}
				{error ? <span role="alert">{error}</span> : !stats && <small>Waiting for worker statistics…</small>}
			</div>
			<Logs/>
		</>
	);
}
