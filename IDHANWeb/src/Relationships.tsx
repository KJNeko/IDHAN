import {Media} from './Viewer';
import {useEffect, useRef, useState} from 'react';
import type {DirectTagRelationships, RelationshipEdit, RelationshipOwner, TagMatch} from '@idhan/client';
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
			<strong title={tag.tag_text}>{tag.tag_text}</strong>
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

function Lookup({domain, choose, label, selected, blocked, preview}: {
	preview?: Choose;
	domain?: number; choose: Choose; label: string; selected?: Set<number>; blocked: Set<number>;
}) {
	const {client} = useArchive();
	const [text, setText] = useState('');
	const [unused, setUnused] = useState(domain === undefined || !selected);
	const term = text.trim();
	const {data, error} = useLoad(JSON.stringify([domain, term, unused]), async signal => {
		if (!term) return [];
		await new Promise(resolve => setTimeout(resolve, 220));
		signal.throwIfAborted();
		return client.autocomplete(term, {
			tag_domains: domain === undefined ? undefined : [domain],
			tag_display_type: 'combined', include_unused: unused, limit: 100,
		}, signal);
	});
	return <>
		<input type="search" aria-label={label}
			   placeholder={label + '…'}
			   value={text} onChange={e => setText(e.target.value)}
			   onKeyDown={e => {
				   if (e.key !== 'Enter' || e.nativeEvent.isComposing) return;
				   const first = data?.find(tag => !selected?.has(tag.tag_id));
				   if (first && !blocked.has(first.tag_id)) {
					   choose(first);
					   e.currentTarget.select();
				   }
			   }}/>
		<label className="rule-unused">
			<input type="checkbox" checked={unused} onChange={e => setUnused(e.target.checked)}/>
			{domain === undefined ? 'Include unused tags' : 'Include tags unused in this domain'}
		</label>
		{term && <>
            <Status error={error} loading={!data} empty={!data?.length && 'No matching tags.'}/>
			{!!data?.length &&
                <small>{data.length === 100 ? 'Top 100 matches' : 'Matches'} · Higher of stored and displayed
                    counts</small>}
            <div className="rule-matches">{data?.map(tag => {
				const cycle = blocked.has(tag.tag_id);
				const match = <button className="match" key={tag.tag_id} aria-pressed={selected?.has(tag.tag_id)}
									  disabled={cycle} onClick={() => choose(tag)}>
					{selected?.has(tag.tag_id) && '✓ '}
					<span title={tag.tag_text}>{tag.tag_text}</span>
					<small>{cycle ? cycleLabel : tag.count.toLocaleString()}</small>
				</button>;
				if (!preview) return match;
				return <div className="rule-match-row" key={tag.tag_id}>
					{match}
					<PreviewButton tag={tag} preview={preview}/>
				</div>;
			})}</div>
        </>}
	</>;
}

function Inspector({links, choose, remove, blocked}: {
	blocked: Set<number>;
	links: DirectTagRelationships; choose: Choose; remove?: (field: Links, tag: Tag) => void;
}) {
	const {client} = useArchive();
	const [offset, page] = useState(0);
	const edges = (Object.keys(groups) as Links[]).flatMap(field => links[field].map(id => ({field, id})));
	const size = 24;
	const {data, error} = useLoad(String(offset), async signal => {
		const names = new Map<number, string>();
		const ids = [...new Set(edges.slice(offset, offset + size).map(edge => edge.id))];
		for (let i = 0; i < ids.length; i += 6) {
			signal.throwIfAborted();
			await Promise.all(ids.slice(i, i + 6).map(async id => {
				try {
					const info = await client.tagInfo(id, signal);
					names.set(id, [info.namespace.text, info.subtag.text].filter(Boolean).join(':'));
				} catch {
					signal.throwIfAborted();
					names.set(id, '#' + id);
				}
			}));
		}
		return names;
	});
	if (!edges.length) return <Status
		empty={remove ? 'No direct relationships in this set.' : 'No direct relationships in this domain.'}/>;
	return <>
		{edges.length > size && <div className="rule-heading">
            <button disabled={!offset} onClick={() => page(offset - size)}>Previous</button>
            <small>{offset + 1}–{Math.min(offset + size, edges.length)} of {edges.length}</small>
            <button disabled={offset + size >= edges.length} onClick={() => page(offset + size)}>Next</button>
        </div>}
		<Status error={error} loading={!data}/>
		{data && (Object.keys(groups) as Links[]).map(field => {
			const rows = edges.slice(offset, offset + size).filter(edge => edge.field === field);
			if (!rows.length) return null;
			return <section key={field} className="rule-group">
				<h3>{groups[field]} · {links[field].length}</h3>
				{rows.map(({id}) => {
					const tag_text = data.get(id) ?? '#' + id;
					const tag = {tag_id: id, tag_text};
					const cycle = blocked.has(id);
					const link = <button className="match" key={id} disabled={cycle} onClick={() => choose(tag)}>
						{tag_text}<small>{cycle ? cycleLabel : '#' + id}</small>
					</button>;
					if (!remove) return link;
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

function batch(mode: Mode, ids: number[], target: number): RelationshipEdit {
	switch (mode) {
		case 'aliases':
			return {kind: 'alias', pairs: ids.map(aliased_id => ({aliased_id, alias_id: target}))};
		case 'parents':
			return {kind: 'parents', pairs: ids.map(parent_id => ({parent_id, child_id: target}))};
		case 'children':
			return {kind: 'parents', pairs: ids.map(child_id => ({child_id, parent_id: target}))};
		case 'siblings':
			return {kind: 'siblings', pairs: ids.map(younger_id => ({younger_id, older_id: target}))};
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
		if (!confirm(`Remove this relationship from “${name}” for every domain using the set?\n${target.tag_text} · ${groups[field]} · ${tag.tag_text}`)) return;

		const other = tag.tag_id;
		const targetId = target.tag_id;
		// The inspector shows both directions of each stored relationship.
		const edits = {
			aliases: batch('aliases', [targetId], other),
			aliased: batch('aliases', [other], targetId),
			parents: batch('parents', [other], targetId),
			children: batch('children', [other], targetId),
			younger_siblings: batch('siblings', [other], targetId),
			older_siblings: batch('siblings', [targetId], other),
		};
		await write(async () => {
			await client.editRelationships(owner, 'remove', edits[field]);
			report(`Removed relationship with ${tag.tag_text} from ${name}`);
		});
	}

	async function save() {
		if (!target || !data || invalid || !pending.length || saving) return;
		await write(async () => {
			// Check every source before the single write. The API replaces existing alias targets.
			if (mode === 'aliases') {
				for (let i = 0; i < pending.length; i += 6) {
					await Promise.all(pending.slice(i, i + 6).map(async tag => {
						const current = await client.directRelationships(owner, tag.tag_id);
						if (current.aliases.length) throw Error(tag.tag_text + ' already has an alias destination. Remove it from the list and retry.');
					}));
				}
			}
			await client.editRelationships(owner, 'create', batch(mode, pending.map(tag => tag.tag_id), target.tag_id));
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
					<button aria-label={'Remove ' + tag.tag_text} onClick={() => toggle(tag)}>
						{tag.tag_text}{linked.has(tag.tag_id) && <small>Already linked</small>} ×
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
			{target ? <>
				<div className="rule-heading">
					{back && <button disabled={backBlocked} title={backBlocked ? cycleLabel : undefined}
                                     onClick={() => changeTarget(history.slice(0, -1))}>← Back</button>}
					<button className="rule-target" onClick={() => showPreview(target)}>{target.tag_text}</button>
					<small>#{target.tag_id}</small>
					<button onClick={() => changeTarget([])}>Change</button>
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
				{data && <Inspector remove={shared ? remove : undefined} key={key} links={data} blocked={selected}
                                    choose={tag => changeTarget([...history, tag])}/>}
			</> : <Lookup domain={id} label={'Find a ' + right.toLowerCase()} blocked={selected}
			              choose={tag => changeTarget([tag])}/>}
		</section>
		{preview && <TagPreview key={preview.tag_id} tag={preview} domain={id} close={() => showPreview(undefined)}/>}
	</>;
}

export function Tags({rev}: { rev: number }) {
	const {domains} = useArchive();
	const [shared, setShared] = useState(false);
	const [selected, select] = useState<number>();
	const [mode, setMode] = useState<Mode>('aliases');
	const [saving, setSaving] = useState(false);
	const active = domains.find(d => d.tag_domain_id === selected) ?? domains[0];
	const props = {rev, saving, setSaving};

	function editor(owner: RelationshipOwner, name: string) {
		return <>
			<div className="rule-toolbar">
				{!shared && active &&
                    <label>Tag domain
                        <select value={active.tag_domain_id} onChange={e => select(Number(e.target.value))}>
							{domains.map(d => <option key={d.tag_domain_id}
							                          value={d.tag_domain_id}>{d.domain_name}</option>)}
                        </select>
                    </label>}
				<div className="rule-types">
					{(Object.keys(modes) as Mode[]).map(key =>
						<button key={key} aria-pressed={mode === key} onClick={() => setMode(key)}>
							{key === 'siblings' ? 'Siblings' : modes[key].left}
						</button>)}
				</div>
			</div>
			<Editor key={JSON.stringify([owner, mode])} owner={owner} name={name} mode={mode} {...props}/>
		</>;
	}

	return <fieldset className="rule-workspace" disabled={saving} aria-label="Tag relationships">
		<nav className="rule-types" aria-label="Relationship scope">
			<button aria-pressed={!shared} onClick={() => setShared(false)}>Domains</button>
			<button aria-pressed={shared} onClick={() => setShared(true)}>Sets</button>
		</nav>
		{shared ? <SetManager key={rev} setSaving={setSaving}>{editor}</SetManager> : active ?
			editor({tag_domain_id: active.tag_domain_id}, active.domain_name) :
			<Status empty="No tag domains available."/>}
	</fieldset>;
}
