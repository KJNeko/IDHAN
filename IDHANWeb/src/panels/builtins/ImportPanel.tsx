/**
 * Import: drag-and-drop or pick files to import into IDHAN. Each file is POSTed to /file/import as raw
 * bytes, not as multipart; the endpoint sniffs the mime from the content. Uploads run through a small
 * concurrency pool so a big drop does not open hundreds of sockets at once.
 * Successfully imported record ids are pushed into the shared selection so other panels can show them.
 */

import {useCallback, useRef, useState, type DragEvent} from 'react';
import type {PanelProps, RecordId} from '../../host/types';
import {RecordInfoView, type RecordInfo} from './RecordInfoView';
import {useRecordMenu} from './recordActions';
import {ImportStorageNotice, useImportStorage} from './importStorage';
import {captureDroppedFiles, collectImportFiles, describeImportError, type ImportSelection} from './importFiles';
import {runImportPool, uploadImportFile} from './fileImport';

type ItemState = 'pending' | 'uploading' | 'done' | 'skipped' | 'error';

interface Item {
	id: number; // local list key
	name: string;
	size: number;
	state: ItemState;
	detail?: string;
	reason?: string;
	recordId?: RecordId;
	info?: RecordInfo;
}

function ImportPanel({host}: PanelProps) {
	const storage = useImportStorage(host);
	const {canImport, check: checkStorage} = storage;
	const [items, setItems] = useState<Item[]>([]);
	const [dragOver, setDragOver] = useState(false);
	const [forceImport, setForceImport] = useState(false);
	const [busy, setBusy] = useState(false);
	const fileInput = useRef<HTMLInputElement>(null);
	const folderInput = useRef<HTMLInputElement>(null);
	const importPending = useRef(false);
	const [reading, setReading] = useState(false);
	const [readErrors, setReadErrors] = useState<string[]>([]);
	const [emptySelection, setEmptySelection] = useState(false);
	const nextId = useRef(0);

	const {openRecordMenu, recordMenu} = useRecordMenu(host);

	const patch = useCallback((id: number, changes: Partial<Item>) => {
		setItems((prev) => prev.map((item) => (item.id === id ? {...item, ...changes} : item)));
	}, []);

	const importFiles = useCallback(
		async (selection: ImportSelection) => {
			if (!canImport || importPending.current) return;
			importPending.current = true;
			setBusy(true);
			setReadErrors([]);
			setEmptySelection(false);
			try {
				if (!await checkStorage()) return;
				setReading(true);
				const collected = await collectImportFiles(selection);
				setReading(false);
				setReadErrors(collected.errors);
				setEmptySelection(collected.files.length === 0 && collected.errors.length === 0);
				const files = collected.files;
				const queued: Item[] = files.map(({file}) => ({
					id: nextId.current++, name: file.name, size: file.size, state: 'pending',
				}));
				setItems(previous => [...queued, ...previous]);
				const imported: RecordId[] = [];
				await runImportPool(files.map(({file}, index) => ({file, item: queued[index]!})), async ({
																											 file,
																											 item
																										 }) => {
					patch(item.id, {state: 'uploading'});
					try {
						const result = await uploadImportFile(host, file, forceImport);
						const recordId = result.recordId;
						if (result.outcome === 'imported') imported.push(recordId);
						patch(item.id, {
							state: result.outcome === 'imported' ? 'done' : 'skipped', detail: `#${recordId}`, recordId,
							reason: result.outcome === 'exists' ? 'already present' : result.outcome === 'deleted' ? 'previously deleted' : undefined,
						});
						try {
							const response = await host.http.fetch(`/records/${recordId}/info`);
							if (response.ok) patch(item.id, {info: await response.json() as RecordInfo});
						} catch { /* Optional metadata does not change the outcome of the import. */
						}
					} catch (error) {
						patch(item.id, {state: 'error', detail: 'failed', reason: describeImportError(error)});
					}
				});

				if (imported.length > 0) {
					host.selection.set(imported);
					host.ui.toast(`Imported ${imported.length} file${imported.length === 1 ? '' : 's'}`, {kind: 'success'});
				}
			} catch (error) {
				setReadErrors(previous => [...previous, `Could not prepare files for import: ${describeImportError(error)}`]);
			} finally {
				importPending.current = false;
				setReading(false);
				setBusy(false);
			}
		},
		[host, forceImport, patch, canImport, checkStorage],
	);

	function onDrop(event: DragEvent) {
		event.preventDefault();
		setDragOver(false);
		if (!canImport || importPending.current) return;
		void importFiles(captureDroppedFiles(event.dataTransfer));
	}

	const done = items.filter((i) => i.state === 'done').length;
	const skipped = items.filter((i) => i.state === 'skipped').length;
	const failed = items.filter((i) => i.state === 'error').length;

	return (
		<div className="panel-body import-panel">
			<ImportStorageNotice storage={storage}/>
			<div
				className={`import-drop${dragOver ? ' is-over' : ''}${!canImport || busy ? ' is-disabled' : ''}`}
				onDragOver={(e) => {
					e.preventDefault();
					if (canImport && !busy) setDragOver(true);
				}}
				onKeyDown={event => {
					if (event.key !== 'Enter' && event.key !== ' ') return;
					event.preventDefault();
					if (canImport && !busy) fileInput.current?.click();
				}}
				onDragLeave={() => setDragOver(false)}
				onDrop={onDrop}
				onClick={() => {
					if (canImport && !busy) fileInput.current?.click();
				}}
				role="button"
				aria-disabled={!canImport || busy}
				tabIndex={canImport && !busy ? 0 : -1}
			>
				<span>Choose files…</span>
				<input
					ref={fileInput}
					type="file"
					multiple
					hidden
					onClick={event => event.stopPropagation()}
					disabled={!canImport || busy}
					onChange={(e) => {
						void importFiles({sources: Array.from(e.target.files ?? [])});
						e.target.value = '';
					}}
				/>
			</div>

			<div className="panel-row">
				<button type="button" className="toolbar-button" disabled={!canImport || busy}
						onClick={() => folderInput.current?.click()}>Choose folder…
				</button>
				<input type="file" multiple hidden aria-label="Import folder"
					   ref={node => {
						   folderInput.current = node;
						   if (node) node.webkitdirectory = true;
					   }}
					   disabled={!canImport || busy}
					   onChange={event => {
						   void importFiles({sources: Array.from(event.target.files ?? [])});
						   event.target.value = '';
					   }}/>
				{reading && <span className="muted" role="status">Reading files and folders…</span>}
			</div>
			{readErrors.length > 0 && <ul className="import-read-errors" role="alert">
				{readErrors.map((error, index) => <li key={index}>{error}</li>)}
            </ul>}
			{emptySelection && <p className="muted" role="status">No files found in the selected folders.</p>}

			<label className="import-force">
				<input type="checkbox" checked={forceImport} disabled={!canImport || busy}
					   onChange={(e) => setForceImport(e.target.checked)}/>
				Force import files with an unknown type
			</label>

			{items.length > 0 && (
				<p className="muted">
					{done} imported{skipped > 0 ? `, ${skipped} skipped` : ''}
					{failed > 0 ? `, ${failed} failed` : ''}
					{busy ? ' (working…)' : ''}
				</p>
			)}

			{items.length > 0 && (
				<ul className="import-items">
					{items.toSorted((left, right) => Number(right.state === 'error') - Number(left.state === 'error')).map((item) => (
						<li key={item.id} className={`import-row state-${item.state}`}>
							<div className="import-row-head">
                <span className="grow" title={item.name}>
                  {item.name}
                </span>
								<span className="muted import-status">
                  {item.detail ?? (item.state === 'error' ? 'failed' : item.state)}
                </span>
							</div>
							{item.reason && (item.state === 'error' || item.state === 'skipped') && (
								<p className="import-reason"
								   role={item.state === 'error' ? 'alert' : undefined}>{item.reason}</p>
							)}
							{item.info && (
								<div className="import-meta">
									<div className="import-meta-info grow">
										<RecordInfoView info={item.info}/>
									</div>
									{item.recordId !== undefined && (
										<img
											className="import-thumb"
											src={host.records.thumbnailUrl(item.recordId, 128)}
											alt={`Thumbnail of #${item.recordId}`}
											loading="lazy"
											decoding="async"
											draggable={false}
											onContextMenu={(event) => openRecordMenu(event, [item.recordId!])}
										/>
									)}
								</div>
							)}
						</li>
					))}
				</ul>
			)}
			{recordMenu}
		</div>
	);
}

export const importPanel = {
	type: 'import',
	title: 'Import',
	description: 'Import files and folders.',
	component: ImportPanel,
	configVersion: 1,
} as const;
