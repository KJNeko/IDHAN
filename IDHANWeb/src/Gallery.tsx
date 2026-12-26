import {TagLabel, useTagOrder} from './TagColors';
import {Fragment, memo, useEffect, useMemo, useState} from 'react';
import type {SearchOptions, SearchSort} from '@idhan/client';
import {Action, bytes, message, Domain, split, Status, TagEditor, useArchive, useLoad} from './ui';
import {useGallery} from './useGallery';
import {Media} from './Viewer';

function Matches({term, choose, domain}: { term: string; choose: (v: string) => void; domain: string }) {
	const {client} = useArchive();
	const {compareMatches} = useTagOrder();
	const {data, error} = useLoad(JSON.stringify([term, domain]), async (s) => {
		await new Promise((resolve) => setTimeout(resolve, 220));
		s.throwIfAborted();
		return client.autocomplete(
			term,
			{limit: 8, tag_domains: domain ? [+domain] : undefined},
			s,
		);
	});
	return (
		<section>
			<Status error={error} loading={!data} empty={!data?.length && 'No matching tags'}/>
			{data?.toSorted(compareMatches).map((t) => (
				<button type="button" className="match" key={t.tag_id} data-tag={t.tag_text} data-tag-id={t.tag_id}
				        onClick={() => choose(t.tag_text)}>
					<TagLabel text={t.tag_text}/>
					<small>{t.count.toLocaleString()}</small>
				</button>
			))}
		</section>
	);
}

const tagBatchSize = 200;

const ResultTags = memo(function ResultTags({counts, query}: {
	counts?: { text: string; count: number }[];
	query: string
}) {
	const {search} = useArchive();
	const {compareTags, resultRank} = useTagOrder();
	const [sort, setSort] = useState('count');
	const [filter, set] = useState('');
	const [limit, show] = useState(tagBatchSize);
	const tags = useMemo(() => counts?.toSorted((a, b) => {
		if (sort === 'a-z') return a.text.localeCompare(b.text);
		if (sort === 'namespace') {
			return resultRank(a.text) - resultRank(b.text) || b.count - a.count || a.text.localeCompare(b.text);
		}
		return b.count - a.count || compareTags(a.text, b.text);
	}) ?? [], [counts, sort, compareTags, resultRank]);
	const term = filter.toLowerCase();
	const matches = term ? tags.filter(({text}) => text.toLowerCase().includes(term)) : tags;
	const active = split(query);
	return (
		<>
			<h3>
				Result tags <span>{counts ? tags.length : '…'}</span>
			</h3>
			<label className="result-tag-sort">
				Sort by
				<select value={sort} onChange={e => {
					setSort(e.target.value);
					show(tagBatchSize);
				}}>
					<option value="count">Count</option>
					<option value="namespace">Namespace</option>
					<option value="a-z">A-Z</option>
				</select>
			</label>
			<input
				type="search"
				aria-label="Filter result tags"
				placeholder="Filter tags"
				value={filter}
				onChange={(e) => {
					set(e.target.value);
					show(tagBatchSize);
				}}
			/>
			<div className="taglist">
				{matches.slice(0, limit).map(({text: t, count: n}) => (
					<button
						key={t}
						data-tag={t}
						className="match"
						aria-pressed={active.includes(t)}
						title={t}
						onClick={() =>
							search((active.includes(t) ? active.filter((x) => x !== t) : [...active, t]).join(', '))
						}
					>
						<TagLabel text={t}/>
						<small>{n}</small>
					</button>
				))}
				{matches.length > limit && (
					<button onClick={() => show(limit + tagBatchSize)}>Show more ({matches.length - limit})</button>
				)}
			</div>
		</>
	);
});

const RecordTags = memo(function RecordTags({tags}: { tags?: string[] }) {
	const {compareTags} = useTagOrder();
	const names = tags?.toSorted(compareTags);
	return <span className="names" title={names?.join(', ')}>
		{names?.map((text, index) => (
			<Fragment key={text}>{index > 0 && ', '}<TagLabel text={text}/></Fragment>
		))}
	</span>;
});

export function Gallery({query, rev, sequence}: {
	query: string | undefined;
	rev: number;
	sequence: (ids: number[]) => void;
}) {
	const {client, open, search, refresh} = useArchive();
	const [text, edit] = useState(query ?? '');
	const [lookupError, fail] = useState('');
	const [focused, focus] = useState(false);
	const [sort, order] = useState<SearchSort>('import_time');
	const [asc, direction] = useState(false);
	const [domain, setDomain] = useState('');
	const [deleted, include] = useState(true);
	const [list, layout] = useState(false);
	const [tileSize, setTileSize] = useState(140);
	const {data: sizes = [128, 256, 512]} = useLoad('thumbnail-sizes', (signal) => client.thumbnailSizes(signal));
	const displaySize = list ? 30 : tileSize;
	const requestSize = sizes.find((size) => size >= displaySize) ?? sizes.at(-1) ?? displaySize;
	const [selected, select] = useState<number[]>([]);
	const [deletion, setDeletion] = useState<AbortController>();
	const [deleteStatus, setDeleteStatus] = useState('');
	const options = useMemo<SearchOptions | undefined>(() => query === undefined ? undefined : ({
		tags: split(query),
		tag_domains: domain ? [+domain] : undefined,
		include_deleted: deleted,
		sort: {by: sort, order: asc ? 'asc' : 'desc'},
	}), [query, domain, deleted, sort, asc, rev]);
	const {
		ids,
		missing,
		loaded,
		tagCounts,
		metadata,
		visible,
		container,
		rowStyle,
		paddingTop,
		paddingBottom,
		loading,
		error,
		retry
	} =
		useGallery(options, rev, list, tileSize);

	const selection = useMemo(() => new Set(selected), [selected]);

	useEffect(() => edit(query ?? ''), [query, rev]);
	useEffect(() => select([]), [options]);
	useEffect(() => sequence(ids), [ids, sequence]);
	useEffect(() => () => deletion?.abort(), [deletion]);

	async function deleteSelected() {
		const total = selected.length;
		const files = total === 1 ? 'the selected file' : `all ${total} selected files`;
		if (!confirm(`Delete ${files}
                      from storage ? Records will remain.This affects everyone using the archive.`))
			return;

		const controller = new AbortController();
		setDeletion(controller);
		let removed = 0;
		let skipped = 0;
		let failed = 0;
		let firstFailure: string | undefined;

		for (const [index, id] of selected.entries()) {
			if (controller.signal.aborted) break;
			setDeleteStatus(`Deleting file ${index + 1} of ${total}…`);
			try {
				if ((await client.record(id).deleteFile()).deleted) removed++;
				else skipped++;
			} catch (error) {
				failed++;
				firstFailure ??= `#${id} — ${message(error)}`;
			}
		}

		const summary = [`${removed} deleted`];
		if (skipped) summary.push(`${skipped} already deleted`);
		if (failed) summary.push(`${failed} failed (first failure ${firstFailure})`);
		const remaining = total - removed - skipped - failed;
		if (remaining) summary.push(`${remaining} unprocessed`);
		setDeleteStatus(summary.join(' · '));
		setDeletion(undefined);
		refresh();
	}

	function sortBy(by: SearchSort) {
		direction(sort === by ? !asc : false);
		order(by);
	}

	const term = text.split(',').at(-1)!.trim();

	async function submit() {
		fail('');
		focus(false);
		const q = text.trim();
		if (/^[0-9a-f]{64}$/i.test(q)) {
			try {
				const result = await client.findRecord(q.toLowerCase());
				if (result) open(result.id);
				else fail('No record matches this SHA-256 hash.');
			} catch (error) {
				fail(message(error));
			}
			return;
		}
		if (/^#\d+$/.test(q)) {
			const id = Number(q.slice(1));
			if (Number.isSafeInteger(id) && id > 0) {
				open(id);
				return;
			}
			fail('Enter a record ID between 1 and 9,007,199,254,740,991.');
			return;
		}
		search(q);
	}

	return (
		<>
			<div className="workspace">
				<aside>
					{loaded < ids.length && (
						<small>Loading metadata · {loaded.toLocaleString()} / {ids.length.toLocaleString()}</small>
					)}
					{query !== undefined &&
                        <ResultTags counts={tagCounts ?? (loading ? undefined : [])} query={query}/>}
				</aside>
				<div className="results">
					<div className="filters">
						<form
							className="row"
							onSubmit={(e) => {
								e.preventDefault();
								submit();
							}}
						>
							<div
								className="finder"
								onBlur={(e) => {
									if (!e.currentTarget.contains(e.relatedTarget)) focus(false);
								}}
							>
								<input
									type="search"
									placeholder="Tags, #ID or SHA-256"
									aria-label="Search comma-separated tags, record ID or SHA-256"
									value={text}
									onFocus={() => focus(true)}
									onChange={(e) => {
										edit(e.target.value);
										fail('');
										focus(true);
									}}
									onKeyDown={(e) => {
										if (e.key === 'Escape') focus(false);
									}}
								/>
								{focused && term && !term.startsWith('#') && !/^[a-f0-9]{64}$/i.test(term) && (
									<div className="popup">
										<Matches
											term={term}
											domain={domain}
											choose={(tag) => {
												const q = [...split(text.slice(0, text.lastIndexOf(',') + 1)), tag].join(', ');
												edit(q);
												focus(false);
												search(q);
											}}
										/>
									</div>
								)}
							</div>
							<button className="primary">Search</button>
						</form>

						<div className="row controls">
							<Domain all value={domain} change={setDomain}/>
							<select aria-label="Sort by" value={sort}
							        onChange={(e) => order(e.target.value as SearchSort)}>
								{[
									'import_time',
									'record_creation_time',
									'file_modified_time',
									'filesize',
									'mime',
									'num_tags',
									'duration',
									'width',
									'height',
									'ratio',
									'num_pixels',
									'framerate',
									'has_audio',
									'hash',
								].map((s) => (
									<option key={s} value={s}>
										{s.replaceAll('_', ' ')}
									</option>
								))}
							</select>
							<button title="Reverse order" onClick={() => direction(!asc)}>
								{asc ? '↑' : '↓'}
							</button>
							<label>
								<input type="checkbox" checked={deleted}
								       onChange={(e) => include(e.target.checked)}/> Include
								deleted
							</label>
							<Action run={async () => open((await client.randomRecord()).id)}>Random</Action>
							{query && <button onClick={() => search('')}>Clear tags</button>}
						</div>
					</div>
					<Status error={lookupError}/>
					{deleteStatus && (
						<section className="row">
							<span role="status">{deleteStatus}</span>
							{deletion ? (
								<button onClick={() => deletion.abort()}>Stop after current file</button>
							) : (
								<button onClick={() => setDeleteStatus('')}>Dismiss</button>
							)}
						</section>
					)}
					{selected.length > 0 && !deletion && (
						<section>
							<div className="row">
								<b>{selected.length} selected</b>
								<button className="viewer-delete" onClick={deleteSelected}>Delete selected files
								</button>
								<button onClick={() => select([])}>Cancel</button>
							</div>
							<TagEditor ids={selected} done={refresh}/>
						</section>
					)}
					<div className="row toolbar">
						{query !== undefined && <span>
							{ids.length.toLocaleString()} records
							{missing > 0 && ' · ' + missing + ' missing'}
						</span>}
						<button disabled={!metadata.size || !!deletion}
						        onClick={() => select([...metadata.keys()])}>Select loaded
						</button>
						<button aria-pressed={list} onClick={() => layout(true)}>
							Details
						</button>
						<button aria-pressed={!list} onClick={() => layout(false)}>
							Thumbnails
						</button>
						{!list && (
							<label className="thumbnail-size">
								Size
								<input type="range" aria-label="Thumbnail size" min="100" max="512"
								       value={tileSize} onChange={(e) => setTileSize(e.target.valueAsNumber)}/>
								<output>{tileSize}px</output>
							</label>
						)}
					</div>
					{error && <div className="row"><Status error={error}/><button onClick={retry}>Retry</button></div>}
					{list && (
						<div className="columns records">
							<span/>
							<span/>
							{(
								[
									['ID', null],
									['Type', 'mime'],
									['Size', 'filesize'],
									['Dimensions', 'num_pixels'],
									['Modified', 'file_modified_time'],
									['Tags', 'num_tags'],
								] as const
							).map(([label, by]) =>
								by ? (
									<button key={label} onClick={() => sortBy(by)}>
										{label}
										{sort === by ? (asc ? ' ↑' : ' ↓') : ''}
									</button>
								) : (
									<span key={label}>{label}</span>
								),
							)}
						</div>
					)}
					<div ref={container} style={{paddingTop, paddingBottom, overflowAnchor: 'none'}}>
						<div className={list ? 'records' : 'grid'} style={rowStyle}>
							{visible.map((id) => {
								const {file, media, tags, kind} = metadata.get(id) ?? {};
								const dimensions = media && 'width' in media ? media.width + ' × ' + media.height : '—';
								return (
									<article key={id}>
										<input
											type="checkbox"
											aria-label={'Select ' + id}
											checked={selection.has(id)}
											disabled={!!deletion}
											onChange={(e) =>
												select(e.target.checked ? [...selected, id] : selected.filter((x) => x !== id))
											}
										/>
										<button className="tile" onClick={() => open(id)}>
											<Media id={id} size={requestSize}/>
											<span>#{id}</span>
											<span
												title={file?.mimeType}>{file?.extension ?? kind ?? file?.mimeType ?? '—'}</span>
											<span>{bytes(file?.sizeBytes)}</span>
											{list && (
												<>
													<span className="dimensions">{dimensions}</span>
													<span
														className="modified">{file?.modifiedAt?.toISOString().slice(0, 10) ?? '—'}</span>
													<RecordTags tags={tags}/>
												</>
											)}
										</button>
									</article>
								);
							})}
						</div>
					</div>
					{query !== undefined && !error && (
						<Status loading={loading} empty={!ids.length && (query ? 'No matches.' : 'No records found.')}/>
					)}
				</div>
			</div>
		</>
	);
}
