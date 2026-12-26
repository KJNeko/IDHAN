import {useEffect, useRef, useState} from 'react';
import {bytes, message, useArchive, type Page} from './ui';
import {Network} from './Network';
import {History} from './History';
import {Jobs} from './Jobs';
import {Downloads, Activity} from './Live';
import {Subscriptions} from './Subscriptions';

export function Tools({page, rev}: { page: Page; rev: number }) {
	switch (page) {
		case 'Downloads':
			return <Downloads key={rev}/>;
		case 'Jobs':
			return <Jobs rev={rev}/>;
		case 'Network':
			return <Network rev={rev}/>;
		case 'Activity':
			return <Activity key={rev}/>;
		case 'Subscriptions':
			return <Subscriptions rev={rev}/>;
		case 'History':
			return <History rev={rev}/>;
		case 'Import':
			return <Upload/>;
	}
}

interface Entry {
	file: File;
	status: string;
	id?: number;
}

function Upload() {
	const {client, open} = useArchive();
	const [entries, set] = useState<Entry[]>([]);
	const [force, toggle] = useState(false);
	const [busy, start] = useState(false);
	const controller = useRef<AbortController>(undefined);
	useEffect(() => () => controller.current?.abort(), []);

	function queue(files: FileList) {
		if (!busy) set((items) => [...items, ...Array.from(files, (file) => ({file, status: 'Queued'}))]);
	}

	async function upload() {
		controller.current = new AbortController();
		const {signal} = controller.current;
		start(true);
		for (const [i, {file, status}] of entries.entries()) {
			if (signal.aborted) break;
			if (status !== 'Queued') continue;

			function update(status: string, id?: number) {
				set((items) => items.with(i, {file, status, id}));
			}

			update('Uploading…');
			try {
				const result = await client.importFile(file, {filename: file.name, force_import: force}, signal);
				if (result.status === 4) update(result.reason);
				else update(['', 'Imported', 'Already present', 'Previously deleted'][result.status]!, result.record_id);
			} catch (e) {
				update(signal.aborted ? 'Canceled' : message(e));
			}
		}
		start(false);
	}

	const count = entries.filter((f) => f.status === 'Queued').length;
	return (
		<>
			<label
				className="drop"
				onDragOver={(e) => e.preventDefault()}
				onDrop={(e) => {
					e.preventDefault();
					queue(e.dataTransfer.files);
				}}
			>
				<b>Drop files here</b>

				<input
					type="file"
					disabled={busy}
					multiple
					onChange={(e) => {
						if (e.target.files) queue(e.target.files);
						e.target.value = '';
					}}
				/>
			</label>
			<div className="row controls">
				<label>
					<input type="checkbox" disabled={busy} checked={force}
					       onChange={(e) => toggle(e.target.checked)}/>{' '}
					Reimport previously deleted files
				</label>
				{busy ? (
					<button onClick={() => controller.current?.abort()}>Stop upload</button>
				) : (
					<>
						<button disabled={!entries.length} onClick={() => set([])}>
							Clear queue
						</button>
						<button className="primary" disabled={!count} onClick={upload}>
							Import {count || ''}
						</button>
					</>
				)}
			</div>
			{busy && <p>Leaving this screen stops the upload.</p>}
			<section className="queue">
				<table>
					<thead>
					<tr>
						<th>Filename</th>
						<th>Size</th>
						<th>Status</th>
						<th>Record</th>
						<th>Action</th>
					</tr>
					</thead>
					<tbody>
					{entries.map(({file, status, id}, i) => (
						<tr key={i}>
							<td>
								<b>{file.name}</b>
							</td>
							<td>{bytes(BigInt(file.size))}</td>
							<td>{status}</td>
							<td>{id && <button onClick={() => open(id)}>#{id}</button>}</td>
							<td>
								{!busy && (
									<button aria-label="Remove from queue" onClick={() => set(entries.toSpliced(i, 1))}>
										×
									</button>
								)}
							</td>
						</tr>
					))}
					</tbody>
				</table>
			</section>
		</>
	);
}
