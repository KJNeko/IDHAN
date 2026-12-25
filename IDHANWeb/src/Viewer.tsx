import {TagLabel, useTagOrder} from './TagColors';
import {tagName} from './tags';
import {useEffect, useRef, useState} from 'react';
import type {IDHANRecord, RecordAnnotation, RecordInfo} from '@idhan/client';
import {Annotations, type ImageSize} from './Annotations';
import {Action, bytes, message, Status, TagEditor, useArchive, useLoad} from './ui';
import {useTagMenu} from './useTagMenu';
import './Viewer.css';
import landscape from './landscape.svg';

const testMedia = import.meta.env.VITE_TEST_MEDIA === 'true';

export function Media({
						  id,
						  preview = false,
						  size = preview ? 1280 : 256,
						  original = false,
						  type,
						  annotations = [],
					  }: {
	id: number;
	preview?: boolean;
	size?: number;
	original?: boolean;
	type?: string;
	/** Drawn over original images, whose pixels match the annotation coordinates. */
	annotations?: RecordAnnotation[];
}) {
	const {client} = useArchive();
	const container = useRef<HTMLSpanElement>(null);
	const [visible, show] = useState(preview);
	const [url, setURL] = useState('');
	const [image, setImage] = useState<ImageSize>();
	const [error, fail] = useState('');
	useEffect(() => {
		if (visible || !container.current) return;
		const observer = new IntersectionObserver((entries) => {
			if (entries.some((item) => item.isIntersecting)) show(true);
		});
		observer.observe(container.current);
		return () => observer.disconnect();
	}, [visible]);
	useEffect(() => {
		if (testMedia || !visible) return;
		const record = client.record(id);
		const controller = new AbortController();
		const {signal} = controller;
		let src = '';
		setURL('');
		setImage(undefined);
		fail('');
		const request = original
			? record.file({}, signal).then((res) => res.blob())
			: record.thumbnail({size}, signal);
		request.then(
			(blob) => {
				if (signal.aborted) return;
				src = URL.createObjectURL(blob);
				setURL(src);
			},
			(e) => {
				if (!signal.aborted) fail(message(e));
			},
		);
		return () => {
			controller.abort();
			if (src) URL.revokeObjectURL(src);
		};
	}, [client, id, original, size, visible]);
	const unsupported = () => fail('This browser cannot display the file.');
	return (
		<span ref={container} className="media">
			{testMedia ? (
				<img src={landscape} alt="Test landscape"/>
			) : error ? (
				<small title={error}>{preview ? error : 'No preview'}</small>
			) : !url ? (
				<small>…</small>
			) : original && type === 'video' ? (
				<video src={url} controls onError={unsupported}/>
			) : original && type === 'audio' ? (
				<audio src={url} controls onError={unsupported}/>
			) : (
				<>
					<img
						src={url}
						alt={'Record #' + id}
						onError={unsupported}
						onLoad={({currentTarget: {naturalWidth: width, naturalHeight: height}}) => setImage({
							width,
							height
						})}
					/>
					{original && image && annotations.length > 0 &&
                        <Annotations annotations={annotations} image={image}/>}
				</>
			)}
		</span>
	);
}

function Sources({record, done}: { record: IDHANRecord; done: () => void }) {
	const [note, write] = useState('');
	const [url, edit] = useState('');
	const [rev, refresh] = useState(0);
	const notes = useLoad(String(rev), (s) => record.notes(s));
	const urls = useLoad(String(rev), (s) => record.urls(s));
	const reload = () => {
		refresh((n) => n + 1);
		done();
	};
	return (
		<>
			<h3>Notes</h3>
			<Status error={notes.error} loading={!notes.data}/>
			{notes.data?.map((n) => (
				<div key={n.note_id} className="viewer-entry">
					<p>{n.text}</p>
					<Action
						run={async () => {
							if (confirm('Remove this note?')) {
								await record.removeNote(n.note_id);
								reload();
							}
						}}
					>
						Remove
					</Action>
				</div>
			))}
			<textarea value={note} placeholder="Write a note" rows={3} onChange={(e) => write(e.target.value)}/>
			{note.trim() && (
				<Action
					run={async () => {
						await record.addNote(note.trim());
						write('');
						reload();
					}}
				>
					Add note
				</Action>
			)}
			<h3>Source URLs</h3>
			<Status error={urls.error} loading={!urls.data}/>
			{urls.data?.map((link) => (
				<div className="viewer-entry" key={link}>
					{/^https?:\/\//i.test(link) ? (
						<a href={link} rel="noreferrer" target="_blank">
							{link}
						</a>
					) : (
						<span>{link}</span>
					)}
					<Action
						run={async () => {
							if (confirm('Remove this source URL?')) {
								await record.removeUrls([link]);
								reload();
							}
						}}
					>
						Remove
					</Action>
				</div>
			))}
			<div className="row">
				<input type="url" placeholder="https://…" value={url} onChange={(e) => edit(e.target.value)}/>
				{url.trim() && (
					<Action
						run={async () => {
							if (!URL.canParse(url) || !['http:', 'https:'].includes(new URL(url).protocol))
								throw Error('Enter an HTTP or HTTPS link.');
							await record.addUrls([url.trim()]);
							edit('');
							reload();
						}}
					>
						Add URL
					</Action>
				)}
			</div>
		</>
	);
}

function StoredTagGroup({record, domain, label, ids, done}: {
	record: IDHANRecord;
	domain: number;
	label: string;
	ids: number[];
	done: () => void;
}) {
	const {client, search} = useArchive();
	const {compareTags} = useTagOrder();
	const {data} = useLoad(JSON.stringify(ids), async signal => {
		return Promise.all(ids.map(async id => {
			try {
				return {id, name: await tagName(client, id, signal), error: undefined};
			} catch (error) {
				return {id, name: '#' + id, error: message(error)};
			}
		}));
	});

	if (!data) return <Status loading/>;
	return <div className="row">
		{data.toSorted((a, b) => compareTags(a.name, b.name)).map(({id, name, error}) => (
			<div className="stored-tag" key={id}>
				<button data-tag={error === undefined ? name : undefined} data-tag-id={id}
				        disabled={error !== undefined}
						title={error ?? 'Search this tag'}
						onClick={() => search(name)}>
					<TagLabel text={name}/>
				</button>
				<Action
					className="stored-tag-remove"
					label={`Remove ${name} from ${label}`}
					run={async () => {
						if (confirm('Remove ' + name + ' from ' + label + ' on this record?')) {
							await record.removeTags(domain, [id]);
							done();
						}
					}}
				>
					×
				</Action>
			</div>
		))}
	</div>;
}

function StoredTags({record, done}: { record: IDHANRecord; done: () => void }) {
	const {domains} = useArchive();
	const [rev, refresh] = useState(0);
	const {data, error} = useLoad(String(rev), (s) => record.tags(s));
	const groups = data?.filter((group) => group.tag_ids.length > 0) ?? [];

	function reload() {
		refresh((n) => n + 1);
		done();
	}

	return (
		<>
			<h3>Edit stored tags</h3>
			<TagEditor ids={[record.id]} done={reload}/>
			<Status error={error} loading={!data} empty={!groups.length && 'No stored tags'}/>
			{groups.map(({tag_domain_id: domain, tag_ids: ids}) => {
				const label = domains.find((d) => d.tag_domain_id === domain)?.domain_name ?? '#' + domain;
				return (
					<section className="stored-tags" key={domain}>
						<h4>{label}</h4>
						<StoredTagGroup domain={domain} label={label} ids={ids} record={record} done={reload}/>
					</section>
				);
			})}
		</>
	);
}

function Related({record}: { record: IDHANRecord }) {
	const {open} = useArchive();
	const related = useLoad('', (s) => record.relationships(s));
	const [distance, set] = useState(8);
	const matches = useLoad(String(distance), (s) => record.similar({distance, limit: 24}, s));
	return (
		<>
			<h3>Relationships</h3>
			<Status
				error={related.error}
				loading={!related.data}
				empty={!Object.values(related.data ?? {}).some((ids) => ids.length) && 'No relationships'}
			/>
			{related.data &&
				Object.entries(related.data).map(
					([name, ids]: [string, number[]]) =>
						ids.length > 0 && (
							<div key={name} className="row">
								{name}
								{ids.map((id) => (
									<button key={id} onClick={() => open(id)}>
										#{id}
									</button>
								))}
							</div>
						),
				)}
			<h3>Similar records</h3>
			<label>
				Maximum distance{' '}
				<select value={distance} onChange={(e) => set(+e.target.value)}>
					{[0, 2, 4, 8, 12, 16].map((n) => (
						<option key={n}>{n}</option>
					))}
				</select>
			</label>
			<Status
				error={matches.error}
				loading={!matches.data}
				empty={!matches.data?.results.length && 'No similar records'}
			/>
			<div className="viewer-matches">
				{matches.data?.results.map(({record_id: id, distance}) => (
					<button key={id} onClick={() => open(id)}>
						<Media id={id}/>
						<small>
							#{id} Δ {distance}
						</small>
					</button>
				))}
			</div>
			{matches.data?.truncated && <small>Showing the first 24 matches</small>}
		</>
	);
}

// Older servers return archive IDs without their containing record IDs.
function ArchiveLookup({id}: { id: number }) {
	const {client, open} = useArchive();
	const request = useRef<AbortController | null>(null);
	useEffect(() => () => request.current?.abort(), []);

	async function findArchive() {
		const controller = new AbortController();
		request.current = controller;
		const {signal} = controller;
		const limit = 64;
		for (let offset = 0; ; offset += limit) {
			const ids = await client.search({tags: ['system:is archive'], limit, offset}, signal);
			if (!ids.length) break;
			const {records} = await client.metadata(ids, signal);
			const parent = records.find((record) => record.archive?.id === id);
			if (parent) {
				if (!signal.aborted) open(parent.id);
				return;
			}
			if (ids.length < limit) break;
		}
		throw Error(`No containing record found for archive ${id}.`);
	}

	return <Action run={findArchive}>{id}</Action>;
}

function Info({
				  data,
				  record,
				  done,
				  close,
			  }: {
	data: RecordInfo;
	record: IDHANRecord;
	done: () => void;
	close: () => void;
}) {
	const {open, openSubscription, search, refresh} = useArchive();
	const [copied, set] = useState(false);
	const {compareTags} = useTagOrder();
	const {file, media, sha256, tags} = data;
	const tagDomains = new Map<string, Set<string>>();
	for (const {text, domain} of tags) {
		const domains = tagDomains.get(text);
		if (domains) domains.add(domain);
		else tagDomains.set(text, new Set([domain]));
	}

	const fields = [
		['Format', file?.mimeType ?? file?.extension],
		['Size', bytes(file?.sizeBytes)],
		['Imported', file?.importedAt?.toLocaleString()],
		['Created', file?.createdAt?.toLocaleString()],
		['Modified', file?.modifiedAt?.toLocaleString()],
		...Object.entries({...media, ...data.archive}),
		...(data.parserFields ?? []),
		...(data.otherFields ?? []),
	];
	return (
		<>
			<table aria-label="Record metadata">
				<tbody>
				{fields.map(
					([key, value], i) =>
						value !== undefined &&
						value !== '' && (
							<tr key={i}>
								<th scope="row">{String(key).replace(/([a-z])([A-Z])/g, '$1 $2')}</th>
								<td>{String(value)}</td>
							</tr>
						),
				)}
				{data.subscriptionIds.length > 0 && (
					<tr>
						<th scope="row">Subscriptions</th>
						<td>
							<div className="row viewer-tags">
								{data.subscriptionIds.map((id) => {
									const sub = data.subscriptions?.find((item) => item.id === id);
									const source = Object.entries(sub?.parameters ?? {})
									.map(([key, value]) => `${key}=${value}`).join(' ');
									const label = [sub?.groupName, source, `#${id}`].filter(Boolean).join(' ');
									return (
										<button key={id} className="viewer-subscription"
												title={sub ? `Open subscription #${id} in ${sub.groupName} (group #${sub.groupId})` : `Open subscription #${id}`}
												onClick={() => openSubscription(id)}>
											{label}
										</button>
									);
								})}
							</div>
						</td>
					</tr>
				)}
				{data.archiveIds.length > 0 && (
					<tr>
						<th scope="row">Archive IDs</th>
						<td>
							<div className="row viewer-tags">
								{data.archiveIds.map((id) => {
									const parents = data.archiveRecords?.filter((item) => item.archiveId === id);
									if (!parents?.length) return <ArchiveLookup key={id} id={id}/>;
									return parents.map(({recordId}) => (
										<button
											key={recordId}
											title={`Open archive ${id} (record #${recordId})`}
											onClick={() => open(recordId)}
										>
											{parents.length === 1 ? id : `${id} (#${recordId})`}
										</button>
									));
								})}
							</div>
						</td>
					</tr>
				)}
				<tr>
					<th scope="row">SHA-256</th>
					<td>
						<code>{sha256}</code>
					</td>
				</tr>
				</tbody>
			</table>
			<div className="row">
				<Action
					run={async () => {
						await navigator.clipboard.writeText(sha256);
						set(true);
					}}
				>
					{copied ? 'Copied' : 'Copy hash'}
				</Action>
			</div>
			<h3>Tags ({tagDomains.size})</h3>
			<div className="row viewer-tags">
				{[...tagDomains].sort(([a], [b]) => compareTags(a, b)).map(([text, domains]) => (
					<button data-tag={text} title={[...domains].join(', ')} key={text} onClick={() => search(text)}>
						<TagLabel text={text}/>
					</button>
				))}
			</div>
			<h3>File actions</h3>
			<div className="row">
				<Action
					run={async () => {
						await record.scanMetadata();
						done();
					}}
				>
					Rescan metadata
				</Action>
				<Action
					className="viewer-delete"
					run={async () => {
						if (
							!confirm(
								'Delete the stored file for record #' + record.id + '? This affects everyone using the archive.',
							)
						)
							return;
						if (!(await record.deleteFile()).deleted) throw Error('File was not deleted.');
						refresh();
						close();
					}}
				>
					Delete file
				</Action>
			</div>
		</>
	);
}

export function Viewer({id, ids, close}: { id: number; ids: number[]; close: () => void }) {
	const {client, open, refresh} = useArchive();
	const tagMenu = useTagMenu(done);
	const ref = useRef<HTMLDialogElement>(null);
	const [playOriginal, setPlayOriginal] = useState(false);
	const [showAnnotations, setShowAnnotations] = useState(true);
	const [previousType, setPreviousType] = useState<string>();
	const [rev, reload] = useState(0);
	const [tab, select] = useState('Details');
	const record = client.record(id);
	const {data, error} = useLoad(id + '-' + rev, (s) => record.info(s));
	const type = data ? data.media?.type ?? data.file?.mimeType?.split('/')[0] : previousType;
	const playable = type === 'video' || type === 'audio';
	const original = type === 'image' || type === 'animation' || (playable && playOriginal);
	const annotations = useLoad(String(id), (s) => record.annotations(s));
	const annotationCount = annotations.data?.length ?? 0;
	const index = ids.indexOf(id);
	const before = ids[index - 1];
	const after = index >= 0 ? ids[index + 1] : undefined;

	function done() {
		// Keep the displayed file mounted while edits refresh the record metadata.
		setPreviousType(type);
		reload((n) => n + 1);
		refresh();
	}

	useEffect(() => {
		const dialog = ref.current!;
		dialog.showModal();
		return () => dialog.close();
	}, []);
	return (
		<dialog
			className="viewer"
			ref={ref}
			aria-label={'Record #' + id}
			onCancel={close}
			onContextMenu={tagMenu.onContextMenu}
			onKeyDown={(e) => {
				if ((e.target as HTMLElement).closest('input,textarea,select,video,audio')) return;
				if (before && e.key === 'ArrowLeft') open(before);
				if (after && e.key === 'ArrowRight') open(after);
			}}
		>
			{tagMenu.menu}
			<div className="viewer-head row">
				<b>Record #{id}</b>
				{data?.file && (
					<small className="viewer-summary">
						{data.file.mimeType}{' '}
						{data.media && 'width' in data.media && data.media.width + ' × ' + data.media.height + ' '}
						{bytes(data.file.sizeBytes)}
					</small>
				)}
				{index >= 0 && (
					<>
						<button
							aria-label="Previous record"
							title="Previous (←)"
							disabled={!before}
							onClick={() => before && open(before)}
						>
							←
						</button>
						<small>
							{index + 1} / {ids.length}
						</small>
						<button
							aria-label="Next record"
							title="Next (→)"
							disabled={!after}
							onClick={() => after && open(after)}
						>
							→
						</button>
					</>
				)}
				<button aria-label="Close record" title="Close (Esc)" onClick={close}>
					×
				</button>
			</div>
			<div className="viewer-main">
				<div className="viewer-stage">
					{data || type || testMedia ? (
						<Media
							key={String(original)}
							id={id}
							preview
							original={original}
							type={type}
							annotations={showAnnotations ? annotations.data : undefined}
						/>
					) : (
						<span className="media"><small>{error || '…'}</small></span>
					)}
					<div className="row">
						{!testMedia && playable && (
							<button onClick={() => setPlayOriginal(!playOriginal)}>
								{original ? 'Preview' : 'Load original ' + bytes(data?.file?.sizeBytes)}
							</button>
						)}
						{annotations.error && <small role="alert">Annotations: {annotations.error}</small>}
						{!testMedia && original && !playable && annotationCount > 0 && (
							<button aria-pressed={showAnnotations} onClick={() => setShowAnnotations(!showAnnotations)}>
								Annotations ({annotationCount})
							</button>
						)}
						{testMedia ? (
							<small>Test image Downloads disabled</small>
						) : (
							<Action
								run={async () => {
									const blob = await (await record.file({download: true})).blob();
									const a = document.createElement('a');
									a.href = URL.createObjectURL(blob);
									a.download =
										(data?.sha256 ?? String(id)) +
										(data?.file?.extension ? '.' + data.file.extension.replace(/^\./, '') : '');
									a.click();
									setTimeout(() => URL.revokeObjectURL(a.href), 60000);
								}}
							>
								Download
							</Action>
						)}
					</div>
				</div>
				<div className="viewer-panel">
					<div className="row">
						{['Details', 'Tags', 'Notes & links', 'Related'].map((name) => (
							<button key={name} aria-pressed={name === tab} onClick={() => select(name)}>
								{name}
							</button>
						))}
					</div>
					<div key={tab} className="viewer-scroll">
						{tab === 'Details' && (
							<>
								<Status error={error} loading={!data}/>
								{data && <Info data={data} record={record} done={done} close={close}/>}
							</>
						)}
						{tab === 'Tags' && <StoredTags record={record} done={done}/>}
						{tab === 'Notes & links' && <Sources record={record} done={done}/>}
						{tab === 'Related' && <Related record={record}/>}
					</div>
				</div>
			</div>
		</dialog>
	);
}
