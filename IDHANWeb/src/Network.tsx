import {useEffect, useState} from 'react';
import type {HostBandwidth} from '@idhan/client';
import {bytes, message, Status, useArchive} from './ui';
import './Network.css';

const windows = [
	{label: 'Last minute', seconds: 60, poll: 1},
	{label: 'Last hour', seconds: 3600, poll: 5},
	{label: 'Last 24 hours', seconds: 86400, poll: 15},
	{label: 'Last 7 days', seconds: 604800, poll: 60},
	{label: 'All time', seconds: 0, poll: 60},
] as const;

type Totals = HostBandwidth['totals'];
const errors = (t: Totals) => t.client_errors + t.server_errors + t.transport_errors;
const average = (ms: number, count: number) => count ? Math.round(ms / count).toLocaleString() + ' ms' : '—';

function useBandwidth(seconds: number, poll: number, rev: number) {
	const {client} = useArchive();
	const [snapshot, setSnapshot] = useState<{ rows: HostBandwidth[]; updated: Date }>();
	const [error, setError] = useState('');
	useEffect(() => {
		const controller = new AbortController();
		const {signal} = controller;
		let timer: number;
		let loading = false;
		setSnapshot(undefined);
		setError('');

		async function load() {
			if (document.hidden || loading) return;
			loading = true;
			try {
				const rows = await client.bandwidth(seconds ? {seconds} : {}, signal);
				if (signal.aborted) return;
				setSnapshot({rows, updated: new Date()});
				setError('');
			} catch (e) {
				if (signal.aborted) return;
				setError(message(e));
			} finally {
				loading = false;
			}
			if (!document.hidden) timer = window.setTimeout(load, poll * 1000);
		}

		function visibilityChanged() {
			window.clearTimeout(timer);
			void load();
		}

		document.addEventListener('visibilitychange', visibilityChanged);
		void load();
		return () => {
			document.removeEventListener('visibilitychange', visibilityChanged);
			controller.abort();
			window.clearTimeout(timer);
		};
	}, [client, seconds, poll, rev]);
	return {snapshot, error};
}

export function Network({rev}: { rev: number }) {
	const [range, setRange] = useState<(typeof windows)[number]>(windows[0]);
	const [filter, setFilter] = useState('');
	const [sort, setSort] = useState('bytes');
	const {snapshot, error} = useBandwidth(range.seconds, range.poll, rev);
	const match = filter.trim().toLowerCase();
	const rows = (snapshot?.rows ?? []).filter(row => row.host.toLowerCase().includes(match));
	rows.sort((a, b) => {
		if (sort === 'requests') return b.totals.requests - a.totals.requests;
		if (sort === 'errors') return errors(b.totals) - errors(a.totals);
		if (sort === 'host') return a.host.localeCompare(b.host);
		return Number(b.totals.bytes_received - a.totals.bytes_received);
	});

	const received = rows.reduce((n, row) => n + row.totals.bytes_received, 0n);
	const requests = rows.reduce((n, row) => n + row.totals.requests, 0);
	const duration = rows.reduce((n, row) => n + row.totals.duration_ms, 0);
	const failures = rows.reduce((n, row) => n + errors(row.totals), 0);

	return (
		<div className="network">
			<div className="toolbar">
				<h1>Downloader traffic</h1>
				{windows.map(w => (
					<button key={w.seconds} aria-pressed={range === w} onClick={() => setRange(w)}>{w.label}</button>
				))}
				<small>
					{snapshot && <>Updated {snapshot.updated.toLocaleTimeString()} · </>}
					Polling every {range.poll} s
				</small>
			</div>
			<Status error={error} loading={!snapshot}/>
			{snapshot && <>
                <div className="row network-controls">
                    <input type="search" aria-label="Filter hostnames" placeholder="Filter hostnames"
                           value={filter} onChange={e => setFilter(e.target.value)}/>
                    <label>Sort by <select value={sort} onChange={e => setSort(e.target.value)}>
                        <option value="bytes">Bytes received</option>
                        <option value="requests">Requests</option>
                        <option value="errors">Errors</option>
                        <option value="host">Hostname</option>
                    </select></label>
                </div>
                <dl>
                    <div>
                        <dt>Hosts</dt>
                        <dd>{rows.length.toLocaleString()}</dd>
                    </div>
                    <div>
                        <dt>Received</dt>
                        <dd>{bytes(received)}</dd>
                    </div>
					{range.seconds > 0 && <div>
                        <dt>Average rate</dt>
                        <dd>{bytes(received / BigInt(range.seconds))}/s</dd>
                    </div>}
                    <div>
                        <dt>Requests</dt>
                        <dd>{requests.toLocaleString()}</dd>
                    </div>
                    <div>
                        <dt>Mean duration</dt>
                        <dd>{average(duration, requests)}</dd>
                    </div>
                    <div>
                        <dt>HTTP and transport errors</dt>
                        <dd>{failures.toLocaleString()}</dd>
                    </div>
                </dl>
				{rows.length ? <table aria-label="Requests by hostname">
					<thead>
					<tr>
						<th>Hostname</th>
						<th>Received</th>
						<th>Share</th>
						<th>Requests</th>
						<th>Mean time</th>
						<th>3xx</th>
						<th>4xx</th>
						<th>429</th>
						<th>5xx</th>
						<th>Transport errors</th>
						<th>Canceled</th>
					</tr>
					</thead>
					<tbody>{rows.map(({host, totals: t}) => {
						const share = received ? Number(t.bytes_received) / Number(received) * 100 : 0;
						return <tr key={host}>
							<td>{host}</td>
							<td title={t.bytes_received.toLocaleString() + ' bytes'}>{bytes(t.bytes_received)}</td>
							<td className="network-share">
								<span style={{width: share + '%'}}/>{share.toFixed(1)}%
							</td>
							<td>{t.requests.toLocaleString()}</td>
							<td>{average(t.duration_ms, t.requests)}</td>
							<td>{t.redirects.toLocaleString()}</td>
							<td>{t.client_errors.toLocaleString()}</td>
							<td>{t.rate_limited.toLocaleString()}</td>
							<td>{t.server_errors.toLocaleString()}</td>
							<td>{t.transport_errors.toLocaleString()}</td>
							<td>{t.canceled.toLocaleString()}</td>
						</tr>;
					})}</tbody>
				</table> : <Status empty={match ? 'No matching hosts.' : 'No recorded traffic in this period.'}/>}
                <p><small>Each finished attempt counts once, including retries. Duration excludes queue time.
                    HTTP 429 is included in 4xx. Bytes are counted as they arrive.</small></p>
            </>}
		</div>
	);
}
