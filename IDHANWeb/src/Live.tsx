import {useCallback, useEffect, useLayoutEffect, useState, useSyncExternalStore} from 'react';
import type {DownloadSessionState, EventStore, LogEntry, LogLevel, StateEventName} from '@idhan/client';
import {message, Status, useArchive} from './ui';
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

function useWatch<T extends StateEventName>(store: EventStore<T>, watch: (enabled: boolean) => Promise<void>) {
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

function SessionItems({session}: { session: DownloadSessionState }) {
	const {
		client: {sessions},
		open,
	} = useArchive();
	const {id, is_subscription, progress} = session;
	const [filter, setFilter] = useState('');
	const [limit, setLimit] = useState(50);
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
	const items = Object.values(session.items)
	.filter((item) => !filter || item.status === filter)
	.sort((a, b) => b.id - a.id);
	return (
		<div className="session-items">
			<div className="row">
				<select
					aria-label="Item status"
					value={filter}
					onChange={(e) => {
						setFilter(e.target.value);
						setLimit(50);
					}}
				>
					<option value="">All items</option>
					{['active', 'pending', 'completed', 'failed_error', 'skipped', 'canceled'].map((s) => (
						<option value={s} key={s}>
							{s === 'failed_error' ? 'failed' : s}
						</option>
					))}
				</select>
				<small>{items.length.toLocaleString()} items</small>
				{progress && (
					<small>
						Run #{progress.run_id} · {progress.done} / {progress.total} · {progress.failed} failed
					</small>
				)}
			</div>
			<Status error={error} empty={!items.length && 'No matching items'}/>
			{items.length > 0 && (
				<table aria-label={'Items for session ' + id}>
					<thead>
					<tr>
						<th>ID</th>
						<th>Parent</th>
						<th>Status</th>
						<th>Source</th>
						<th>Records</th>
					</tr>
					</thead>
					<tbody>
					{items.slice(0, limit).map((item) => (
						<tr key={item.id}>
							<td>{item.id}</td>
							<td>{item.parent_id ?? '—'}</td>
							<td className={item.status === 'failed_error' ? 'failed' : ''}>
								{item.status === 'failed_error' ? 'failed' : item.status}
							</td>
							<td className="session-text">
								{item.url ??
									(item.generator_invocation &&
										Object.entries(item.generator_invocation).map(([k, v]) => (
											<span key={k}>
													<small>{k} </small>
												{typeof v === 'object' ? JSON.stringify(v) : String(v)}{' '}
												</span>
										)))}
								{item.error_message && <div className="failed">{item.error_message}</div>}
							</td>
							<td>
								<div className="row">
									{Object.entries(item.records ?? {}).map(([key, record]) => (
										<button key={key} onClick={() => open(Number(key))}>
											#{key}
											{record.existing ? ' · existing' : ''}
										</button>
									))}
								</div>
							</td>
						</tr>
					))}
					</tbody>
				</table>
			)}
			{items.length > limit && <button onClick={() => setLimit(limit + 50)}>Show more items</button>}
		</div>
	);
}

const statuses = ['pending', 'running', 'completed', 'failed', 'canceled', 'skipped'] as const;

function Session({session}: { session: DownloadSessionState }) {
	const [expanded, toggle] = useState(false);
	const {id, name, counts, active, is_subscription} = session;
	const finished = counts ? counts.completed + counts.failed + counts.canceled + counts.skipped : 0;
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
				<td className="session-text">{name || 'Untitled'}</td>
				<td>{is_subscription ? 'Subscription' : 'Download'}</td>
				<td className={active ? 'running' : ''}>{active ? 'Active' : 'Idle'}</td>
				<td className="session-number">{total ? Math.floor((finished * 100) / total) + '%' : '—'}</td>
				{statuses.map((label) => (
					<td className={'session-number ' + (counts?.[label] ? label : '')} key={label}>
						{counts?.[label].toLocaleString() ?? '—'}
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
		client: {sessions},
	} = useArchive();
	const error = useWatch(
		sessions,
		useCallback((enabled) => sessions.watchList(enabled), [sessions]),
	);
	const [term, edit] = useState('');
	const [filter, choose] = useState('');
	const list = Object.values(sessions.sessions)
	.filter((s) => {
		if (
			(filter === 'active' && !s.active) ||
			(filter === 'failed' && !s.counts?.failed) ||
			(filter === 'subscription' && !s.is_subscription)
		)
			return false;
		return [s.name, s.id].join(' ').toLowerCase().includes(term.trim().toLowerCase());
	})
	.sort((a, b) => Number(!!b.active) - Number(!!a.active) || b.id - a.id);
	return (
		<>
			<StreamNotice/>
			<div className="row">
				<input
					type="search"
					placeholder="Find session by name or ID"
					value={term}
					onChange={(e) => edit(e.target.value)}
				/>
				<select aria-label="Download sessions" value={filter} onChange={(e) => choose(e.target.value)}>
					<option value="">All sessions</option>
					<option value="active">Active</option>
					<option value="failed">With failures</option>
					<option value="subscription">Subscriptions</option>
				</select>
			</div>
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
							<Session session={s} key={s.id}/>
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
