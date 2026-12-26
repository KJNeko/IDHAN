import {useEffect, useState} from 'react';
import type {JobStatus} from '@idhan/client';
import {message, Status, useArchive, useLoad} from './ui';
import './Jobs.css';

function timestamp(seconds?: number) {
	return seconds === undefined ? '—' : new Date(seconds * 1000).toLocaleString();
}

function summary(payload: unknown) {
	if (!payload || typeof payload !== 'object') return '';
	return Object.entries(payload).flatMap(([key, value]) => {
		if (key === 'phase' && typeof value === 'string') return [value];
		if (!key.endsWith('_count') || typeof value !== 'number') return [];
		return [value.toLocaleString() + ' ' + key.slice(0, -6).replaceAll('_', ' ')];
	}).join(' · ');
}

function JobRow({job}: { job: JobStatus }) {
	const [expanded, expand] = useState(false);
	return (
		<tr>
			<td>
				<strong>{job.job_name}</strong>
				<div><small>#{String(job.job_id)}{job.continuous && ' · Continuous'}</small></div>
			</td>
			<td className={job.status}>{job.status}</td>
			<td>{timestamp(job.start_time)}</td>
			<td>{timestamp(job.end_time)}</td>
			<td>
				{job.error && <div role="alert">{job.error}</div>}
				{summary(job.response ?? job.progress)}
				<details onToggle={e => expand(e.currentTarget.open)}>
					<summary>Details</summary>
					{expanded && <>
						<small>{job.location}</small>
						{job.progress !== undefined && <><h3>Progress</h3><pre>{JSON.stringify(job.progress, null, 2)}</pre></>}
						{job.response !== undefined && <><h3>Result</h3><pre>{JSON.stringify(job.response, null, 2)}</pre></>}
					</>}
				</details>
			</td>
		</tr>
	);
}

export function Jobs({rev}: { rev: number }) {
	const {client} = useArchive();
	const api = client.jobApi;
	const sizes = useLoad(String(rev), signal => client.thumbnailSizes(signal));
	const [jobs, setJobs] = useState<JobStatus[]>();
	const [loadError, setLoadError] = useState('');
	const [revision, reload] = useState(0);
	const [task, setTask] = useState('thumbnails');
	const [busy, setBusy] = useState(false);
	const [notice, setNotice] = useState('');
	const [error, setError] = useState('');

	useEffect(() => {
		const controller = new AbortController();
		const {signal} = controller;
		let timer: number;
		async function poll() {
			try {
				const snapshot = await api.list(signal);
				if (signal.aborted) return;
				setJobs(snapshot.sort((a, b) => Number(a.completed) - Number(b.completed)
					|| (b.start_time ?? 0) - (a.start_time ?? 0)));
				setLoadError('');
			} catch (e) {
				if (signal.aborted) return;
				setLoadError(message(e));
			}
			timer = window.setTimeout(poll, 3000);
		}
		void poll();
		return () => {
			controller.abort();
			window.clearTimeout(timer);
		};
	}, [api, rev, revision]);

	async function run(action: () => Promise<string>) {
		setBusy(true);
		setNotice('');
		setError('');
		try {
			setNotice(await action());
			reload(r => r + 1);
		} catch (e) {
			setError(message(e));
		} finally {
			setBusy(false);
		}
	}

	function queue(form: FormData) {
		if (task === 'urls' && !confirm('Normalize URLs and merge duplicate entries across the archive?')) return;
		if (task === 'all' && !confirm('Rescan metadata for every file in the archive?')) return;

		function submit() {
			if (task === 'vacuum') return api.vacuumDatabase();
			if (task === 'urls') return api.deduplicateUrls();
			if (task === 'all') return api.rescanMetadata('all');
			if (task === 'records') {
				const ids = String(form.get('records')).trim().split(/[,\s]+/);
				if (ids.some(id => !/^\d+$/.test(id))) throw Error('Enter record IDs separated by commas or spaces.');
				return api.rescanMetadata([...new Set(ids.map(Number))]);
			}
			return api.generateThumbnails(Number(form.get('size')));
		}

		void run(async () => 'Queued job #' + await submit());
	}

	function clearFinished() {
		if (!confirm('Clear all completed and failed job results from the server for everyone?')) return;
		void run(async () => {
			await api.clearFinished();
			return 'Cleanup requested. Finished jobs will disappear after the next server cleanup.';
		});
	}

	const active = jobs?.filter(job => !job.completed).length ?? 0;
	const finished = (jobs?.length ?? 0) - active;
	return (
		<div className="jobs">
			<form className="filters" onSubmit={e => {
				e.preventDefault();
				queue(new FormData(e.currentTarget));
			}}>
				<label>New job <select value={task} onChange={e => setTask(e.target.value)}>
					<option value="thumbnails">Generate missing thumbnails for all files</option>
					<option value="records">Rescan metadata for record IDs</option>
					<option value="all">Rescan all metadata</option>
					<option value="urls">Deduplicate URLs</option>
					<option value="vacuum">Vacuum and analyze database</option>
				</select></label>
				{task === 'thumbnails' && <label>Size <select name="size" defaultValue="256" key={sizes.data?.join()}>
					{(sizes.data ?? [256]).map(size => <option key={size} value={size}>{size}px</option>)}
				</select></label>}
				{task === 'vacuum' &&
                    <small>Refreshes statistics for all IDHAN tables. May increase disk activity.</small>}
				{task === 'records' && <input name="records" aria-label="Record IDs" placeholder="12, 34, 56" required/>}
				<button className="primary" disabled={busy || (task === 'thumbnails' && sizes.data?.length === 0)}>
					Queue job
				</button>
				{task === 'thumbnails' && sizes.data?.length === 0 && <small>No cacheable sizes configured.</small>}
				{task === 'thumbnails' && sizes.error && <small role="alert">Using 256px · {sizes.error}</small>}
			</form>
			{notice && <p role="status">{notice}</p>}
			<Status error={error}/>
			<div className="toolbar">
				{jobs && <strong>{active} running · {finished} finished</strong>}
				<small>Updates every 3 seconds</small>
				<button disabled={busy || !finished} onClick={clearFinished}>Clear finished</button>
			</div>
			<Status error={loadError} loading={!jobs} empty={!jobs?.length && 'No jobs on the server.'}/>
			{!!jobs?.length && <table aria-label="Server jobs">
				<thead><tr><th>Job</th><th>Status</th><th>Started</th><th>Finished</th><th>Progress and results</th></tr></thead>
				<tbody>{jobs.map(job => <JobRow key={job.job_id} job={job}/>)}</tbody>
			</table>}
		</div>
	);
}
