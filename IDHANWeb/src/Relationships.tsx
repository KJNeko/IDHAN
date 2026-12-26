import {TagLabel, useTagOrder} from './TagColors';
import {tagName, tagParts} from './tags';
import {Media} from './Viewer';
import {memo, type ReactNode, useEffect, useMemo, useRef, useState} from 'react';
import type {IDHANClient, DirectTagRelationships, RelationshipEdit, RelationshipOwner, TagMatch} from '@idhan/client';
import {message, Status, useArchive, useLoad} from './ui';
import {SetManager} from './SetManager';
import './Relationships.css';

type Tag = Pick<TagMatch, 'tag_id' | 'tag_text'>;
type Choose = (tag: Tag) => void;
const cycleLabel = 'Cycle · same tag';
type Links = keyof DirectTagRelationships;

const groups = {
	aliases: 'Aliases to',
	aliased: 'Aliases for this tag',
	parents: 'Parents',
	children: 'Children',
	younger_siblings: 'Suppresses',
	older_siblings: 'Suppressed by',
} satisfies Record<Links, string>;

function TagPreview({tag, domain, close}: { tag: Tag; domain?: number; close: () => void }) {
	const {client, open} = useArchive();
	const end = useRef<HTMLSpanElement>(null);
	const [ids, setIds] = useState<number[]>([]);
	const [complete, setComplete] = useState(false);
	const [error, setError] = useState('');

	useEffect(() => {
		if (!end.current) return;
		const controller = new AbortController();
		const {signal} = controller;
		const limit = 64;
		const observer = new IntersectionObserver(async entries => {
			if (!entries.some(entry => entry.isIntersecting) || signal.aborted) return;
			observer.disconnect();
			try {
				const page = await client.search({
					tag_ids: [tag.tag_id], tag_domains: domain === undefined ? undefined : [domain],
					display: 'storage', include_deleted: false, limit, offset: ids.length,
				}, signal);
				if (signal.aborted) return;
				setComplete(page.length < limit);
				setIds(previous => [...previous, ...page]);
			} catch (e) {
				if (!signal.aborted) setError(message(e));
			}
		}, {root: end.current.parentElement, rootMargin: '0px 300px'});
		observer.observe(end.current);
		return () => {
			observer.disconnect();
			controller.abort();
		};
	}, [client, domain, tag.tag_id, ids.length]);

	return <section className="rule-preview" aria-label="Tagged records">
		<div className="rule-heading">
			<strong data-tag={tag.tag_text} data-tag-id={tag.tag_id} title={tag.tag_text}><TagLabel
				text={tag.tag_text}/></strong>
			<small>{domain === undefined ? 'All domains' : 'Selected domain'} · Stored tags</small>
			<button aria-label="Close tag preview" onClick={close}>×</button>
		</div>
		<div className="rule-strip" tabIndex={0}>
			{ids.map(id => <button key={id} aria-label={`Open record #${id}`} onClick={() => open(id)}>
				<Media id={id}/>
			</button>)}
			{!complete && !error && <span ref={end} role="status">Loading…</span>}
			{error && <span role="alert">{error}</span>}
			{complete && !ids.length && <span role="status">No records with this stored tag.</span>}
		</div>
	</section>;
}

function PreviewButton({tag, preview}: { tag: Tag; preview: Choose }) {
	const label = 'Preview records tagged ' + tag.tag_text;
	return <button className="rule-preview-button" aria-label={label} title={label} onClick={() => preview(tag)}>
		<svg aria-hidden="true" width="15" height="15" viewBox="0 0 20 20" fill="none" stroke="currentColor"
			 strokeWidth="2" strokeLinecap="round">
			<circle cx="8" cy="8" r="6"/>
			<path d="M12.5 12.5L18 18"/>
		</svg>
	</button>;
}

function Lookup({domain, choose, label, selected, blocked, preview, setSaving}: {
	preview?: Choose;
	setSaving?: (value: boolean) => void;
	domain?: number; choose: Choose; label: string; selected?: Set<number>; blocked: Set<number>;
}) {
	const {client} = useArchive();
	const searchInput = useRef<HTMLInputElement>(null);
	const [text, setText] = useState('');
	const [failure, fail] = useState('');
	const [unused, setUnused] = useState(domain === undefined || !selected || !!setSaving);
	const term = text.trim();
	const {compareMatches} = useTagOrder();
	const {data: results, error} = useLoad(JSON.stringify([domain, term, unused]), async signal => {
		if (!term) return;
		await new Promise(resolve => setTimeout(resolve, 220));
		signal.throwIfAborted();
		const matches = await client.autocomplete(term, {
			tag_domains: domain === undefined ? undefined : [domain],
			tag_display_type: 'combined', include_unused: unused, limit: 100,
		}, signal);
		const parts = tagParts(term);
		let exact = matches.find(tag => tag.tag_text === term)?.tag_id;
		if (setSaving && !exact && parts.subtag.trim()) {
			[exact] = await client.lookupTags([parts], signal);
		}
		return {matches, exact};
	});
	const data = results?.matches.toSorted(compareMatches);
	const exact = results?.exact;
	const extra = setSaving && exact && !data?.some(tag => tag.tag_id === exact)
		? {tag_id: exact, tag_text: term} : undefined;

	function pick(tag: Tag) {
		choose(tag);
		fail('');
		if (setSaving) {
			setText('');
			searchInput.current?.focus();
		}
	}

	async function create() {
		if (!setSaving) return;
		setSaving(true);
		fail('');
		try {
			const tag_id = await client.createTag(tagParts(term));
			pick({tag_id, tag_text: term});
		} catch (e) {
			fail(message(e));
		} finally {
			setSaving(false);
		}
	}

	return <>
		<input ref={searchInput} type="search" aria-label={label}
			   placeholder={label + '…'}
			   value={text} onChange={e => {
			setText(e.target.value);
			fail('');
		}}
			   onKeyDown={e => {
				   if (e.key !== 'Enter' || e.nativeEvent.isComposing) return;
				   const first = extra ?? data?.find(tag => tag.tag_id === exact) ??
					   data?.find(tag => !selected?.has(tag.tag_id) && !blocked.has(tag.tag_id));
				   if (first && !blocked.has(first.tag_id) && !selected?.has(first.tag_id)) {
					   pick(first);
					   e.currentTarget.select();
				   }
			   }}/>
		<label className="rule-unused">
			<input type="checkbox" checked={unused} onChange={e => setUnused(e.target.checked)}/>
			{domain === undefined || setSaving ? 'Include unused tags' : 'Include tags unused in this domain'}
		</label>
		<div className="rule-matches">
			{term && <Status error={failure || error} loading={!data}
                             empty={!data?.length && !extra && 'No matching tags.'}/>}
			{setSaving && exact === 0 && <>
                <button className="match" onClick={create}>Create “{term}”</button>
                <small>Creates the tag immediately, even if you cancel the relationship.</small>
            </>}
			{extra && <button className="match" disabled={blocked.has(extra.tag_id) || selected?.has(extra.tag_id)}
                              onClick={() => pick(extra)}><TagLabel text={extra.tag_text}/><small>Exact match</small>
            </button>}
			{!!data?.length &&
                <small>{data.length === 100 ? 'Top 100 matches' : 'Matches'} · Higher of stored and displayed
                    counts</small>}
			{data?.map(tag => {
				const cycle = blocked.has(tag.tag_id);
				const match = <button className="match" key={tag.tag_id} data-tag={tag.tag_text}
	                                  data-tag-id={tag.tag_id} aria-pressed={selected?.has(tag.tag_id)}
									  disabled={cycle || (!!setSaving && selected?.has(tag.tag_id))}
	                                  onClick={() => pick(tag)}>
					{selected?.has(tag.tag_id) && '✓ '}
					<span title={tag.tag_text}><TagLabel text={tag.tag_text}/></span>
					<small>{cycle ? cycleLabel : tag.count.toLocaleString()}</small>
				</button>;
				if (!preview) return match;
				return <div className="rule-match-row" key={tag.tag_id}>
					{match}
					<PreviewButton tag={tag} preview={preview}/>
				</div>;
			})}
		</div>
	</>;
}

function useEdgePage(links: DirectTagRelationships, fields: readonly Links[]) {
	const {client} = useArchive();
	const [offset, page] = useState(0);
	const edges = fields.flatMap(field => links[field].map(id => ({field, id})));
	const size = 24;
	const {data, error} = useLoad(String(offset), async signal => {
		const names = new Map<number, string>();
		const ids = [...new Set(edges.slice(offset, offset + size).map(edge => edge.id))];
		for (let i = 0; i < ids.length; i += 6) {
			signal.throwIfAborted();
			await Promise.all(ids.slice(i, i + 6).map(async id => {
				try {
					names.set(id, await tagName(client, id, signal));
				} catch {
					signal.throwIfAborted();
					// Leave unresolved tags without a copy action.
				}
			}));
		}
		return names;
	});
	const pagination = edges.length > size && <div className="rule-heading">
        <button disabled={!offset} onClick={() => page(offset - size)}>Previous</button>
        <small>{offset + 1}–{Math.min(offset + size, edges.length)} of {edges.length}</small>
        <button disabled={offset + size >= edges.length} onClick={() => page(offset + size)}>Next</button>
    </div>;
	return {rows: edges.slice(offset, offset + size), total: edges.length, pagination, data, error};
}

function Inspector({links, choose, remove, blocked}: {
	blocked: Set<number>;
	links: DirectTagRelationships; choose: Choose; remove: (field: Links, tag: Tag) => void;
}) {
	const {rows: edges, pagination, data, error} = useEdgePage(links, Object.keys(groups) as Links[]);
	if (!edges.length) return <Status empty="No direct relationships."/>;
	return <>
		{pagination}
		<Status error={error} loading={!data}/>
		{data && (Object.keys(groups) as Links[]).map(field => {
			const rows = edges.filter(edge => edge.field === field);
			if (!rows.length) return null;
			return <section key={field} className="rule-group">
				<h3>{groups[field]} · {links[field].length}</h3>
				{rows.map(({id}) => {
					const tag_text = data.get(id) ?? '#' + id;
					const tag = {tag_id: id, tag_text};
					const cycle = blocked.has(id);
					const link = <button className="match" key={id} data-tag={data.get(id)} data-tag-id={id}
					                     disabled={cycle} onClick={() => choose(tag)}>
						<TagLabel text={tag_text}/><small>{cycle ? cycleLabel : '#' + id}</small>
					</button>;
					return <div className="rule-link" key={id}>
						{link}
						<button aria-label={`Remove ${groups[field]} · ${tag_text}`}
								onClick={() => remove(field, tag)}>Remove
						</button>
					</div>;
				})}
			</section>;
		})}
	</>;
}

const modes = {
	aliases: {left: 'Aliases', right: 'Final tag', existing: 'aliased'},
	parents: {left: 'Parents', right: 'Child', existing: 'parents'},
	children: {left: 'Children', right: 'Parent', existing: 'children'},
	siblings: {left: 'Suppressed siblings', right: 'Suppressing tag', existing: 'younger_siblings'},
} as const;

type Mode = keyof typeof modes;

const relationships = {
	Alias: {
		left: 'Alias', right: 'Final tag', incoming: 'aliased', outgoing: 'aliases',
		hint: 'Aliases on the left resolve to the final tag on the right.',
	},
	Parent: {
		left: 'Child', right: 'Parent', incoming: 'children', outgoing: 'parents',
		hint: 'A record with any child on the left inherits every parent on the right.',
	},
	Sibling: {
		left: 'Suppressed tag', right: 'Suppressing tag', incoming: 'younger_siblings', outgoing: 'older_siblings',
		hint: 'The tag on the right suppresses the tag on the left when both are present.',
	},
} as const;

export type RelationshipKind = keyof typeof relationships;
type Pair = { left: Tag; right: Tag };

function orient(field: Links, target: Tag, other: Tag): Pair {
	return field === relationships[kindFor(field)].incoming
		? {left: other, right: target} : {left: target, right: other};
}

function batch(kind: RelationshipKind, rows: Pair[]): RelationshipEdit {
	switch (kind) {
		case 'Alias':
			return {
				kind: 'alias',
				pairs: rows.map(({left, right}) => ({aliased_id: left.tag_id, alias_id: right.tag_id}))
			};
		case 'Parent':
			return {
				kind: 'parents',
				pairs: rows.map(({left, right}) => ({child_id: left.tag_id, parent_id: right.tag_id}))
			};
		case 'Sibling':
			return {
				kind: 'siblings',
				pairs: rows.map(({left, right}) => ({younger_id: left.tag_id, older_id: right.tag_id}))
			};
	}
}

function kindFor(field: Links): RelationshipKind {
	if (field === 'aliased' || field === 'aliases') return 'Alias';
	if (field === 'parents' || field === 'children') return 'Parent';
	return 'Sibling';
}

async function validateAdditions(client: IDHANClient, owner: RelationshipOwner, kind: RelationshipKind, rows: Pair[],
								 removals: Pair[] = []) {
	// The API replaces existing alias destinations. Check every source before writing.
	if (kind === 'Alias') {
		const sources = new Set<number>();
		for (const {left} of rows) {
			if (sources.has(left.tag_id)) throw Error(left.tag_text + ' can only resolve to one destination.');
			sources.add(left.tag_id);
		}
		for (let i = 0; i < rows.length; i += 6) {
			await Promise.all(rows.slice(i, i + 6).map(async ({left}) => {
				const current = await client.directRelationships(owner, left.tag_id);
				const retained = current.aliases.some(id => !removals.some(pair =>
					pair.left.tag_id === left.tag_id && pair.right.tag_id === id));
				if (retained) throw Error(left.tag_text + ' already has an alias destination.');
			}));
		}
	}
}

type EditorProps = {
	rev: number;
	saving: boolean;
	setSaving: (value: boolean) => void;
};

function Editor({owner, name, mode, rev, saving, setSaving}: EditorProps & {
	owner: RelationshipOwner; name: string; mode: Mode;
}) {
	const {client, search} = useArchive();
	const [preview, showPreview] = useState<Tag>();
	const [list, setList] = useState<Tag[]>([]);
	const [history, navigate] = useState<Tag[]>([]);
	const [revision, reload] = useState(0);
	const [failure, fail] = useState('');
	const [success, report] = useState('');
	const {left, right, existing} = modes[mode];
	const target = history.at(-1);
	const id = owner.tag_domain_id;
	const shared = owner.set_id !== undefined;
	const key = JSON.stringify([owner, target?.tag_id, rev, revision]);
	const {data, error} = useLoad(key, async signal => {
		if (target) return client.directRelationships(owner, target.tag_id, signal);
	});
	const selected = new Set(list.map(tag => tag.tag_id));
	const linked = new Set(data?.[existing]);
	const pending = list.filter(tag => !linked.has(tag.tag_id));
	const invalid = target && selected.has(target.tag_id);
	const back = history.at(-2);
	const backBlocked = back && selected.has(back.tag_id);

	function toggle(tag: Tag) {
		if (tag.tag_id === target?.tag_id) return;
		fail('');
		report('');
		setList(selected.has(tag.tag_id) ? list.filter(t => t.tag_id !== tag.tag_id) : [...list, tag]);
	}

	function changeTarget(next: Tag[]) {
		const nextTarget = next.at(-1);
		if (nextTarget && selected.has(nextTarget.tag_id)) return;
		fail('');
		report('');
		navigate(next);
		showPreview(nextTarget);
	}

	async function write(change: () => Promise<void>) {
		setSaving(true);
		fail('');
		report('');
		try {
			await change();
			reload(n => n + 1);
		} catch (e) {
			fail(message(e));
		} finally {
			setSaving(false);
		}
	}

	async function remove(field: Links, tag: Tag) {
		if (!target || saving) return;
		if (!confirm(`Remove this relationship from “${name}”${shared ? ' for every domain using the set' : ''}?\n${target.tag_text} · ${groups[field]} · ${tag.tag_text}`)) return;

		await write(async () => {
			await client.editRelationships(owner, 'remove', batch(kindFor(field), [orient(field, target, tag)]));
			report(`Removed relationship with ${tag.tag_text} from ${name}`);
		});
	}

	async function save() {
		if (!target || !data || invalid || !pending.length || saving) return;
		await write(async () => {
			const kind = kindFor(existing);
			const pairs = pending.map(tag => orient(existing, target, tag));
			await validateAdditions(client, owner, kind, pairs);
			await client.editRelationships(owner, 'create', batch(kind, pairs));
			report(`Saved ${pending.length} in ${name} · ${left} → ${target.tag_text}`);
			setList([]);
		});
	}

	return <>
		<section className="rule-panel">
			<h2>{left} · {list.length}
				{!!list.length && <button onClick={() => {
					setList([]);
					fail('');
				}}>Clear list</button>}
			</h2>
			{!!list.length && <div className="rule-list">
				{list.map(tag => <span key={tag.tag_id}>
					<button data-tag={tag.tag_text} data-tag-id={tag.tag_id} aria-label={'Remove ' + tag.tag_text}
					        onClick={() => toggle(tag)}>
						<TagLabel text={tag.tag_text}/>{linked.has(tag.tag_id) && <small>Already linked</small>} ×
					</button>
					<PreviewButton tag={tag} preview={showPreview}/>
				</span>)}
            </div>}
			<Lookup domain={id} label={'Find ' + left.toLowerCase()} selected={selected}
					blocked={new Set(target ? [target.tag_id] : [])} choose={toggle} preview={showPreview}/>
		</section>
		<span className="rule-arrow" aria-hidden="true">→</span>
		<section className="rule-panel">
			<h2>{right}</h2>
			<Lookup domain={id} label={'Find a ' + right.toLowerCase()} blocked={selected}
					choose={tag => changeTarget([tag])}/>
			{target && <>
				<div className="rule-heading">
					{back && <button disabled={backBlocked} title={backBlocked ? cycleLabel : undefined}
                                     onClick={() => changeTarget(history.slice(0, -1))}>← Back</button>}
					<button className="rule-target" data-tag={target.tag_text} data-tag-id={target.tag_id}
                            onClick={() => showPreview(target)}><TagLabel text={target.tag_text}/></button>
					<small>#{target.tag_id}</small>
                    <button onClick={() => changeTarget([])}>Clear</button>
				</div>
				<button className="primary rule-save" disabled={!data || invalid || !pending.length || saving}
				        onClick={save}>
					{saving ? 'Saving…' : `Add ${pending.length} ${pending.length === 1 ? 'relationship' : 'relationships'} to ${shared ? 'set ' : ''}${name}`}
				</button>
				{failure && <p role="alert">{failure}</p>}
				{success && <p role="status" className="rule-success">{success}</p>}
				<div className="rule-heading">
					<h3>Direct relationships</h3>
					<button onClick={() => search(target.tag_text)}>Search library</button>
				</div>
				<Status error={error} loading={!data}/>
				{error && <button onClick={() => reload(n => n + 1)}>Retry</button>}
				{data && <Inspector remove={remove} key={key} links={data} blocked={selected}
                                    choose={tag => changeTarget([...history, tag])}/>}
            </>}
		</section>
		{preview && <TagPreview key={preview.tag_id} tag={preview} domain={id} close={() => showPreview(undefined)}/>}
	</>;
}

const listModes = ['aliases', 'parents', 'siblings'] as const;
type ListMode = typeof listModes[number];

const DomainColumns = memo(function DomainColumns({id, ...props}: Omit<EditorProps, 'saving'> & { id: number }) {
	return <div className="domain-columns">
		{listModes.map(mode => <RelationshipBrowser key={mode} owner={{tag_domain_id: id}} mode={mode} {...props}/>)}
	</div>;
});

export function Tags({rev}: { rev: number }) {
	const {domains} = useArchive();
	const [shared, setShared] = useState(false);
	const [visited, visit] = useState<number[]>([]);
	const [mode, setMode] = useState<Mode>('aliases');
	const [inspect, setInspect] = useState(false);
	const [saving, setSaving] = useState(false);
	const active = domains.find(d => d.tag_domain_id === visited.at(-1)) ?? domains[0];
	const props = {rev, saving, setSaving};

	function editor(owner: RelationshipOwner, name: string) {
		const key = JSON.stringify([owner, mode]);
		return <>
			<div className="rule-toolbar">
				{(inspect ? Object.keys(modes) as Mode[] : listModes).map(key =>
					<button key={key} aria-pressed={mode === key} onClick={() => setMode(key)}>
						{key === 'siblings' ? 'Siblings' : key === 'parents' && !inspect ? 'Parents & children' : modes[key].left}
					</button>)}
			</div>
			{inspect ? <Editor key={key} owner={owner} name={name} mode={mode} {...props}/> :
				<RelationshipBrowser key={key} owner={owner} mode={mode === 'children' ? 'parents' : mode} {...props}/>}
		</>;
	}

	return <fieldset className="rule-workspace" disabled={saving} aria-label="Tag relationships">
		<nav className="rule-types" aria-label="Relationship scope">
			<button aria-pressed={!shared} onClick={() => setShared(false)}>Domains</button>
			<button aria-pressed={shared} onClick={() => setShared(true)}>Sets</button>
			<button className="rule-inspect" aria-pressed={inspect} onClick={() => {
				if (mode === 'children') setMode('parents');
				setInspect(!inspect);
			}}>{inspect ? 'Show all relationships' : 'Inspect by tag'}</button>
		</nav>
		{shared ? <SetManager key={rev} setSaving={setSaving}>{editor}</SetManager> : active ? <>
			<nav className="rule-types domain-tabs" aria-label="Tag domains">
				{domains.map(({tag_domain_id: id, domain_name}) =>
					<button key={id} aria-pressed={active.tag_domain_id === id}
							onClick={() => visit(ids => [...ids.filter(value => value !== id), id])}>
						{domain_name}
					</button>)}
			</nav>
			{inspect ? editor({tag_domain_id: active.tag_domain_id}, active.domain_name) :
				domains.map(({tag_domain_id: id, domain_name}, index) => {
					if (index !== 0 && !visited.includes(id)) return null;
					return <section className="domain-rules" key={id} hidden={active.tag_domain_id !== id}
									aria-label={domain_name}>
						<DomainColumns id={id} rev={rev} setSaving={setSaving}/>
					</section>;
				})}
		</> : <Status empty="No tag domains available."/>}
	</fieldset>;
}

function pairKey({left, right}: Pair) {
	return left.tag_id + ':' + right.tag_id;
}

function PairInput({label, domain, value, opposite, single, change, setSaving}: {
	label: string; domain?: number; value: Tag[]; opposite: Tag[]; single: boolean;
	change: (tags: Tag[]) => void; setSaving: (value: boolean) => void;
}) {
	return <section>
		<div className="pair-label">{label}</div>
		<div className="pair-selection" aria-label={label} role="list">
			{value.map(tag => <div key={tag.tag_id} role="listitem">
				<button title={tag.tag_text} aria-label={'Remove ' + tag.tag_text} data-tag={tag.tag_text}
						data-tag-id={tag.tag_id} onClick={() => change(value.filter(t => t.tag_id !== tag.tag_id))}>
					<TagLabel text={tag.tag_text}/> ×
				</button>
			</div>)}
		</div>
		<Lookup label={'Find ' + label.toLowerCase()} domain={domain} setSaving={setSaving}
				selected={new Set(value.map(tag => tag.tag_id))} blocked={new Set(opposite.map(tag => tag.tag_id))}
				choose={tag => change(single ? [tag] : [...value, tag])}/>
	</section>;
}

type DialogProps = {
	text: string;
	tagId?: number;
	owner: RelationshipOwner;
	name: string;
	kind: RelationshipKind;
	done: () => void;
	close: () => void;
};

function useTagRelationships(text: string, tagId: number | undefined, owner: RelationshipOwner, revision = 0) {
	const {client} = useArchive();
	return useLoad(JSON.stringify([text, tagId, owner, revision]), async signal => {
		const id = tagId ?? (await client.lookupTags([tagParts(text)], signal))[0];
		if (!id) throw Error('Could not find ' + text);
		return {target: {tag_id: id, tag_text: text}, links: await client.directRelationships(owner, id, signal)};
	});
}

export function TagRelationshipList({text, tagId, owner}: Pick<DialogProps, 'text' | 'tagId' | 'owner'>) {
	const {client} = useArchive();
	const {data, error} = useTagRelationships(text, tagId, owner);
	const list = useRef<HTMLDivElement>(null);
	const [names, setNames] = useState(new Map<number, string>());

	useEffect(() => {
		const root = list.current;
		if (!root || !data) return;
		const controller = new AbortController();
		const {signal} = controller;
		const requested = new Set<number>();
		// Large groups can contain thousands of tags. Resolve names as rows approach the viewport.
		const observer = new IntersectionObserver(entries => {
			for (const {target, isIntersecting} of entries) {
				if (!isIntersecting || signal.aborted) continue;
				observer.unobserve(target);
				const id = Number(target.getAttribute('data-tag-id'));
				if (requested.has(id)) continue;
				requested.add(id);
				tagName(client, id, signal).then(name => {
					if (!signal.aborted) setNames(previous => new Map(previous).set(id, name));
				}).catch(() => {
					// Keep the ID visible if the name is unavailable.
				});
			}
		}, {root, rootMargin: '100px 0px'});
		root.querySelectorAll('[data-tag-id]').forEach(row => observer.observe(row));
		return () => {
			observer.disconnect();
			controller.abort();
		};
	}, [client, data]);

	const fields = (Object.keys(groups) as Links[]).filter(field => data?.links[field].length);
	return <div className="tag-menu-links" ref={list} role="region" aria-label="Direct relationships" tabIndex={0}>
		<Status error={error} loading={!data} empty={!fields.length && 'No direct relationships.'}/>
		{data && fields.map(field => <section key={field}>
			<strong>{groups[field]} · {data.links[field].length}</strong>
			{data.links[field].map(id => <div key={id} data-tag-id={id}><TagLabel text={names.get(id) ?? '#' + id}/>
			</div>)}
		</section>)}
	</div>;
}

export function TagRelationshipEdit(props: DialogProps) {
	const {text, tagId, owner, name, kind, close} = props;
	const dialog = useRef<HTMLDialogElement>(null);
	const [revision, retry] = useState(0);
	const [saving, setSaving] = useState(false);
	const {data, error} = useTagRelationships(text, tagId, owner, revision);

	useEffect(() => {
		const popup = dialog.current!;
		popup.showModal();
		return () => popup.close();
	}, []);

	return <dialog ref={dialog} className="relationship-dialog" aria-labelledby="relationship-title"
				   onKeyDown={event => event.stopPropagation()}
				   onCancel={event => {
					   event.preventDefault();
					   event.stopPropagation();
					   if (!saving) close();
				   }}>
		<strong className="selected-tag" title={text}>{text}</strong>
		<fieldset className="rule-panel" disabled={saving}>
			<h2 id="relationship-title">{kind} relationships
				<span>{owner.set_id === undefined ? 'Domain' : 'Set'} · {name}</span>
			</h2>
			<p>{relationships[kind].hint}</p>
			{owner.set_id !== undefined && <p>Changes affect every domain using this set.</p>}
			{data ? <DialogPairs {...props} {...data} saving={saving} setSaving={setSaving}/> :
				<>
					<Status error={error} loading={!data}/>
					{error && <button onClick={() => retry(n => n + 1)}>Retry</button>}
					<button onClick={close}>Cancel</button>
				</>}
		</fieldset>
	</dialog>;
}

function RelationshipBrowser({owner, mode, rev, setSaving}: Omit<EditorProps, 'saving'> & {
	owner: RelationshipOwner; mode: ListMode;
}) {
	const {client} = useArchive();
	const [revision, refresh] = useState(0);
	const [filter, setFilter] = useState('');
	const [busy, setBusy] = useState(false);
	const kind = kindFor(modes[mode].existing);
	const {data, error} = useLoad(JSON.stringify([owner, mode, rev, revision]), async signal => {
		const rules = await client.listTagRelationships(owner, mode, signal);
		return rules.map(({source_id, source_text, target_id, target_text}) => {
			const source = {tag_id: source_id, tag_text: source_text};
			const target = {tag_id: target_id, tag_text: target_text};
			return kind === 'Sibling' ? {left: target, right: source} : {left: source, right: target};
		});
	});
	const term = filter.trim().toLowerCase();
	const visible = useMemo(() => term ? data?.filter(({left, right}) =>
		left.tag_text.toLowerCase().includes(term) || right.tag_text.toLowerCase().includes(term)) : data, [data, term]);

	return <section className="rule-panel rule-browser">
		<h2 title={relationships[kind].hint}>
			{mode === 'siblings' ? 'Siblings' : modes[mode].left}
			<input type="search" aria-label={'Filter ' + mode} placeholder="Filter either tag…"
				   value={filter} onChange={event => setFilter(event.target.value)}/>
		</h2>
		<PairEditor owner={owner} kind={kind}
					listStatus={!data && <div className="pair-status">
                        <Status error={error} loading/>
						{error && <button onClick={() => refresh(n => n + 1)}>Retry</button>}
                    </div>}
					existing={visible ?? []} saved={data} total={data?.length} saving={busy} setSaving={value => {
			setBusy(value);
			setSaving(value);
		}} done={() => refresh(n => n + 1)}/>
	</section>;
}

function DialogPairs({target, links, ...props}: DialogProps & {
	target: Tag; links: DirectTagRelationships; saving: boolean; setSaving: (value: boolean) => void;
}) {
	const rule = relationships[props.kind];
	const {rows, total, pagination, data, error} = useEdgePage(links, [rule.incoming, rule.outgoing]);
	const existing = rows.map(({field, id}) => orient(field, target, {
		tag_id: id, tag_text: data?.get(id) ?? '#' + id,
	}));
	return <PairEditor {...props} target={target} links={links} existing={existing} total={total}
					   controls={<>{pagination}<Status error={error} loading={!data && total > 0}/></>}/>;
}

// The full list stays searchable. Keep only a viewport and a buffer of rows in the DOM.
const rowHeight = 28;
const rowBuffer = 10;

function PairEditor({
	                    target, links, owner, kind, close, done, saving, setSaving, existing, saved, total, controls,
						listStatus
                    }: Pick<DialogProps, 'owner' | 'kind' | 'done'> & Omit<EditorProps, 'rev'> & {
	target?: Tag; links?: DirectTagRelationships; close?: () => void;
	existing: Pair[]; saved?: Pair[]; total?: number; controls?: ReactNode; listStatus?: ReactNode;
}) {
	const {client} = useArchive();
	const rule = relationships[kind];
	const [removals, setRemovals] = useState<Pair[]>([]);
	const [removedInDialog, setRemovedInDialog] = useState(new Set<string>());
	const [pending, setPending] = useState<Pair[]>([]);
	const [left, setLeft] = useState<Tag[]>(kind !== 'Sibling' && target ? [target] : []);
	const [right, setRight] = useState<Tag[]>(kind === 'Sibling' && target ? [target] : []);
	const [failure, fail] = useState('');
	const [scrollRow, setScrollRow] = useState(0);
	const start = Math.max(0, Math.min(scrollRow - pending.length, existing.length - 16) - rowBuffer);
	const end = Math.min(existing.length, start + 16 + 2 * rowBuffer);
	const removing = new Set(removals.map(pairKey));
	const hasDraft = left.length > 0 && right.length > 0;
	const hasSelection = left.length > 0 || right.length > 0;
	const hasChanges = pending.length > 0 || removals.length > 0;

	function toggleRemoval(pair: Pair) {
		const key = pairKey(pair);
		fail('');
		setRemovals(removing.has(key) ? removals.filter(row => pairKey(row) !== key) : [...removals, pair]);
	}

	function draftPairs() {
		const pairs = new Map(pending.map(pair => [pairKey(pair), pair]));
		const savedKeys = new Set(saved?.map(pairKey));
		for (const source of left) {
			for (const destination of right) {
				if (source.tag_id === destination.tag_id) throw Error(source.tag_text + ' cannot be related to itself.');
				const linkedToTarget = target && links && (
					(destination.tag_id === target.tag_id && links[rule.incoming].includes(source.tag_id)) ||
					(source.tag_id === target.tag_id && links[rule.outgoing].includes(destination.tag_id))
				);
				const pair = {left: source, right: destination};
				if ((linkedToTarget && !removedInDialog.has(pairKey(pair))) || savedKeys.has(pairKey(pair))) {
					if (kind === 'Parent') continue;
					throw Error(source.tag_text + ' and ' + destination.tag_text + ' are already linked.');
				}
				pairs.set(pairKey(pair), pair);
			}
		}
		if (!pairs.size) throw Error('All selected relationships already exist.');
		return [...pairs.values()];
	}

	async function submit(step: 'stage' | 'apply') {
		if (saving) return;
		fail('');
		let removed = false;
		try {
			const pairs = hasDraft ? draftPairs() : pending;
			if (step === 'stage') {
				setPending(pairs);
				setLeft([]);
				setRight([]);
				return;
			}

			setSaving(true);
			await validateAdditions(client, owner, kind, pairs, removals);
			if (removals.length) {
				await client.editRelationships(owner, 'remove', batch(kind, removals));
				setRemovals([]);
				removed = true;
			}
			if (pairs.length) await client.editRelationships(owner, 'create', batch(kind, pairs));
			setPending([]);
			if (hasDraft) {
				setLeft([]);
				setRight([]);
			}
			done();
		} catch (e) {
			if (removed) {
				if (close) setRemovedInDialog(new Set([...removedInDialog, ...removing]));
				else done();
			}
			fail((removed ? 'Removals saved. Could not add relationships. ' : '') + message(e));
		} finally {
			if (step === 'apply') setSaving(false);
		}
	}

	function row(pair: Pair, draft: boolean) {
		const key = pairKey(pair);
		if (!draft && removedInDialog.has(key)) return null;
		const marked = removing.has(key);
		return <tr key={key} style={{height: rowHeight}}
		           className={draft ? 'pending-pair' : marked ? 'removed-pair' : undefined}>
			{[pair.left, pair.right].map(tag => <td key={tag.tag_id} title={tag.tag_text}
													data-tag={tag.tag_text} data-tag-id={tag.tag_id}><TagLabel
				text={tag.tag_text}/></td>)}
			<td>
				<button onClick={() => {
					if (draft) setPending(pending.filter(item => pairKey(item) !== key));
					else toggleRemoval(pair);
				}}>{draft || marked ? 'Undo' : 'Remove'}</button>
			</td>
		</tr>;
	}

	return <>
		<div className="rule-heading pair-summary">
			<strong>
				{!target && total !== undefined && existing.length !== total && existing.length + ' of '}
				{total === undefined ? '—' : total - removedInDialog.size} saved
				{pending.length > 0 && ' · +' + pending.length}
				{removals.length > 0 && ' · −' + removals.length}
			</strong>
			<button disabled={!hasChanges && !hasSelection} onClick={() => {
				setLeft([]);
				setRight([]);
				setPending([]);
				setRemovals([]);
				fail('');
			}}>Clear
			</button>
			<button disabled={!hasDraft} onClick={() => submit('stage')}>Add to list</button>
		</div>
		{controls}
		<div className="pair-table"
		     onScroll={event => setScrollRow(Math.floor(event.currentTarget.scrollTop / rowHeight))}>
			<table aria-label={kind + ' relationships'}>
				<thead>
				<tr>
					<th>{rule.left}</th>
					<th>{rule.right}</th>
					<th>Change</th>
				</tr>
				</thead>
				<tbody>
				{pending.map(pair => row(pair, true))}
				{start > 0 && <tr aria-hidden="true" style={{height: start * rowHeight}}/>}
				{existing.slice(start, end).map(pair => row(pair, false))}
				{end < existing.length &&
                    <tr aria-hidden="true" style={{height: (existing.length - end) * rowHeight}}/>}
				</tbody>
			</table>
			{listStatus}
			{!listStatus && !existing.length && !pending.length && <p className="empty">
				{total ? 'No matching relationships.' : target ? 'No direct relationships for this tag.' : 'No saved relationships.'}
            </p>}
		</div>
		<div className="pair-inputs">
			<PairInput label={rule.left} value={left} opposite={right} domain={owner.tag_domain_id}
					   single={kind === 'Sibling' && right.length > 1} setSaving={setSaving} change={value => {
				setLeft(value);
				fail('');
			}}/>
			<button aria-label="Swap tags" title="Swap tags" disabled={kind === 'Alias' && left.length > 1}
					onClick={() => {
						setLeft(right);
						setRight(left);
						fail('');
					}}>⇄
			</button>
			<PairInput label={rule.right} value={right} opposite={left} domain={owner.tag_domain_id}
					   single={kind === 'Alias' || (kind === 'Sibling' && left.length > 1)} setSaving={setSaving}
			           change={value => {
						   setRight(value);
						   fail('');
					   }}/>
		</div>
		<div className="relationship-actions">
			{failure && <p role="alert">{failure}</p>}
			<button className="primary" disabled={!hasChanges && !hasDraft}
					onClick={() => submit('apply')}>{saving ? 'Saving…' : 'Apply'}</button>
			{close && <button onClick={close}>Cancel</button>}
		</div>
	</>;
}
