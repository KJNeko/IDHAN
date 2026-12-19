import {Relationships} from './Relationships';
import {useEffect, useMemo, useState} from 'react';
import type {RecordInfo, SearchSort} from '@idhan/client';
import {Action, bytes, message, Domain, split, Status, TagEditor, useArchive, useLoad} from './ui';
import {Media} from './Viewer';

function Matches({term, choose, domain}: { term: string; choose: (v: string) => void; domain?: string }) {
	const {client} = useArchive();
	const {data, error} = useLoad(JSON.stringify([term, domain]), async (s) => {
		await new Promise((resolve) => setTimeout(resolve, 220));
		s.throwIfAborted();
		return client.autocomplete(
			term,
			{limit: domain === undefined ? 100 : 8, tag_domains: domain ? [+domain] : undefined},
			s,
		);
	});
	return (
		<section>
			<Status error={error} loading={!data} empty={!data?.length && 'No matching tags'}/>
			{data?.map((t) => (
				<button type="button" className="match" key={t.tag_id} onClick={() => choose(t.tag_text)}>
					{t.tag_text}
					<small>{t.count.toLocaleString()}</small>
				</button>
			))}
		</section>
	);
}

function TagSearch() {
	const {domains, search} = useArchive();
	const [term, set] = useState('');
	return (
		<>
			<input
				type="search"
				placeholder="Search tags"
				value={term}
				onChange={(e) => set(e.target.value)}
			/>
			{term.trim() ? (
				<Matches term={term.trim()} choose={search}/>
			) : (
				<>
					<h3>Tag domains</h3>
					{domains.map((d) => (
						<section key={d.tag_domain_id}>
							{d.domain_name} · #{d.tag_domain_id}
						</section>
					))}
				</>
			)}
		</>
	);
}

const limit = 48;

function PageTags({records, query}: { records: RecordInfo[]; query: string }) {
	const {search} = useArchive();
	const [filter, set] = useState('');
	const tags = useMemo(() => {
		const counts = new Map<string, number>();
		for (const record of records) {
			for (const tag of new Set(record.tags.map((t) => t.text))) counts.set(tag, (counts.get(tag) ?? 0) + 1);
		}
		return [...counts].sort(([a, n], [b, m]) => m - n || a.localeCompare(b));
	}, [records]);
	const active = split(query);
	return (
		<>
			<h3>
				Tags on page <span>{tags.length}</span>
			</h3>
			<input
				type="search"
				aria-label="Filter page tags"
				placeholder="Filter tags"
				value={filter}
				onChange={(e) => set(e.target.value)}
			/>
			<div className="taglist">
				{tags
				.filter(([t]) => t.toLowerCase().includes(filter.toLowerCase()))
				.map(([t, n]) => (
					<button
						key={t}
						className="match"
						aria-pressed={active.includes(t)}
						title={t}
						onClick={() =>
							search((active.includes(t) ? active.filter((x) => x !== t) : [...active, t]).join(', '))
						}
					>
						<span>{t}</span>
						<small>{n}</small>
					</button>
				))}
			</div>
		</>
	);
}

export function Gallery({query, rev, sequence}: { query: string; rev: number; sequence: (ids: number[]) => void }) {
	const {client, open, search, refresh} = useArchive();
	const [text, edit] = useState(query);
	const [lookupError, fail] = useState('');
	const [focused, focus] = useState(false);
	const [sort, order] = useState<SearchSort>('import_time');
	const [asc, direction] = useState(false);
	const [domain, setDomain] = useState('');
	const [deleted, include] = useState(false);
	const [list, layout] = useState(true);
	const [selected, select] = useState<number[]>([]);
	const [offset, page] = useState(0);
	const filter = JSON.stringify([query, domain, sort, asc, deleted]);
	const [previous, remember] = useState(filter);
	if (previous !== filter) {
		remember(filter);
		page(0);
		select([]);
	}
	useEffect(() => edit(query), [query, rev]);
	const {data, error} = useLoad(JSON.stringify([filter, offset, rev]), async (s) => {
		const hit = await client.search(
			{
				tags: split(query),
				tag_domains: domain ? [+domain] : undefined,
				include_deleted: deleted,
				sort: {by: sort, order: asc ? 'asc' : 'desc'},
				offset,
				limit,
			},
			s,
		);
		const batch = await client.metadata(hit.record_ids ?? [], s);
		return {...batch, next: hit.truncated, count: hit.record_ids?.length ?? 0};
	});
	useEffect(() => {
		sequence(data?.records.map((r) => r.id) ?? []);
		select([]);
	}, [data, sequence]);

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
			if (id > 0 && id <= 2147483647) {
				open(id);
				return;
			}
			fail('Enter a record ID between 1 and 2147483647.');
			return;
		}
		page(0);
		search(q);
	}

	return (
		<>
			<div className="workspace">
				<aside>{data && <PageTags records={data.records} query={query}/>}</aside>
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
												page(0);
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
					{selected.length > 0 && (
						<section>
							<div className="row">
								<b>{selected.length} selected</b>
								<button onClick={() => select([])}>Cancel</button>
							</div>
							<TagEditor ids={selected} done={refresh}/>
						</section>
					)}
					<Status
						error={error}
						loading={!data}
						empty={
							!data?.count &&
							(offset
								? 'End of results'
								: query
									? 'No matches.'
									: 'No records found.')
						}
					/>
					<div className="row toolbar">
						<span>
							{data?.count ? offset + 1 + '–' + (offset + data.count) : 0} records{' '}
							{data?.missing.length ? ' · ' + data.missing.length + ' missing' : ''}
						</span>
						<button disabled={!data?.records.length}
						        onClick={() => select(data?.records.map((r) => r.id) ?? [])}>
							Select page
						</button>
						<button aria-pressed={list} onClick={() => layout(true)}>
							Details
						</button>
						<button aria-pressed={!list} onClick={() => layout(false)}>
							Thumbnails
						</button>
						<div className="row pager">
							<button
								disabled={!offset}
								onClick={() => {
									page(offset - limit);
									window.scrollTo(0, 0);
								}}
							>
								Previous
							</button>
							Page {offset / limit + 1}
							<button
								disabled={!data?.next}
								onClick={() => {
									page(offset + limit);
									window.scrollTo(0, 0);
								}}
							>
								Next
							</button>
						</div>
					</div>
					{data && (
						<div className={list ? 'records' : 'grid'}>
							{list && (
								<div className="columns">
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
							{data.records.map(({id, file, media, tags, kind}) => {
								const names = tags.map((t) => t.text).join(', ');
								const dimensions = media && 'width' in media ? media.width + ' × ' + media.height : '—';
								return (
									<article key={id}>
										<input
											type="checkbox"
											aria-label={'Select ' + id}
											checked={selected.includes(id)}
											onChange={(e) =>
												select(e.target.checked ? [...selected, id] : selected.filter((x) => x !== id))
											}
										/>
										<button className="tile" onClick={() => open(id)}>
											<Media id={id}/>
											<span>#{id}</span>
											<span
												title={file?.mimeType}>{file?.extension ?? kind ?? file?.mimeType ?? '—'}</span>
											<span>{bytes(file?.sizeBytes)}</span>
											{list && (
												<>
													<span className="dimensions">{dimensions}</span>
													<span
														className="modified">{file?.modifiedAt?.toISOString().slice(0, 10) ?? '—'}</span>
													<span className="names" title={names}>
														{names}
													</span>
												</>
											)}
										</button>
									</article>
								);
							})}
						</div>
					)}
				</div>
			</div>
		</>
	);
}

export function Tags({rev}: { rev: number }) {
	const [relationships, show] = useState(false);
	return (
		<>
			<nav className="toolbar" aria-label="Tag tools">
				<button aria-pressed={!relationships} onClick={() => show(false)}>Find tags</button>
				<button aria-pressed={relationships} onClick={() => show(true)}>Relationships</button>
			</nav>
			{relationships ? <Relationships rev={rev}/> : <TagSearch/>}
		</>
	);
}
