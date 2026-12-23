import {Media} from './Viewer';
import {useEffect, useRef, useState} from 'react';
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
			<strong data-tag={tag.tag_text} data-tag-id={tag.tag_id} title={tag.tag_text}>{tag.tag_text}</strong>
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
				const match = <button className="match" key={tag.tag_id} data-tag={tag.tag_text}
	                                  data-tag-id={tag.tag_id} aria-pressed={selected?.has(tag.tag_id)}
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
	links: DirectTagRelationships; choose: Choose; remove?: (field: Links, tag: Tag) => void;
}) {
	const {rows: edges, pagination, data, error} = useEdgePage(links, Object.keys(groups) as Links[]);
	if (!edges.length) return <Status
		empty={remove ? 'No direct relationships in this set.' : 'No direct relationships in this domain.'}/>;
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

const relationships = {
	Alias: {
		left: 'Alias', right: 'Final tag', incoming: 'aliased', outgoing: 'aliases',
		hint: 'Aliases on the left resolve to the final tag on the right.',
	},
	Parent: {
		left: 'Parent', right: 'Child', incoming: 'parents', outgoing: 'children',
		hint: 'The child on the right inherits the parent on the left.',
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
				pairs: rows.map(({left, right}) => ({parent_id: left.tag_id, child_id: right.tag_id}))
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

async function addRelationships(client: IDHANClient, owner: RelationshipOwner, kind: RelationshipKind, rows: Pair[]) {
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
				if (current.aliases.length) throw Error(left.tag_text + ' already has an alias destination.');
			}));
		}
	}
	await client.editRelationships(owner, 'create', batch(kind, rows));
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

		await write(async () => {
			await client.editRelationships(owner, 'remove', batch(kindFor(field), [orient(field, target, tag)]));
			report(`Removed relationship with ${tag.tag_text} from ${name}`);
		});
	}

	async function save() {
		if (!target || !data || invalid || !pending.length || saving) return;
		await write(async () => {
			await addRelationships(client, owner, kindFor(existing), pending.map(tag => orient(existing, target, tag)));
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
					<button className="rule-target" data-tag={target.tag_text} data-tag-id={target.tag_id}
					        onClick={() => showPreview(target)}>{target.tag_text}</button>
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

function tagParts(text: string) {
	const separator = text.indexOf(':');
	return {namespace: separator < 0 ? '' : text.slice(0, separator), subtag: text.slice(separator + 1)};
}

function pairKey({left, right}: Pair) {
	return left.tag_id + ':' + right.tag_id;
}

function splitTags(input: string) {
	return input.split(/[,\n]/).map(value => value.trim()).filter(Boolean);
}

function PairInput({label, domain, value, change}: {
	label: string; domain?: number; value: string; change: (value: string) => void;
}) {
	const names = splitTags(value);
	return <section>
		<label>{label}
			<textarea rows={3} value={value} placeholder="Type or paste tags" onChange={e => change(e.target.value)}/>
		</label>
		<Lookup label={'Find ' + label.toLowerCase()} domain={domain} blocked={new Set()}
				choose={({tag_text}) => {
					if (!names.includes(tag_text)) change([...names, tag_text].join('\n'));
				}}/>
	</section>;
}

type DialogProps = {
	text: string;
	tagId?: number;
	owner: RelationshipOwner;
	name: string;
	action: 'Add' | 'Remove';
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

async function tagName(client: IDHANClient, id: number, signal: AbortSignal) {
	const info = await client.tagInfo(id, signal);
	return [info.namespace.text, info.subtag.text].filter(Boolean).join(':');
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
			{data.links[field].map(id => <div key={id} data-tag-id={id}>{names.get(id) ?? '#' + id}</div>)}
		</section>)}
	</div>;
}

export function TagRelationshipEdit(props: DialogProps) {
	const {text, tagId, owner, name, action, kind, close} = props;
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
			<h2 id="relationship-title">{action} {kind.toLowerCase()} relationships
				<span>{owner.set_id === undefined ? 'Domain' : 'Set'} · {name}</span>
			</h2>
			<p>{relationships[kind].hint}</p>
			{owner.set_id !== undefined && <p>Changes affect every domain using this set.</p>}
			{data ? <PairEditor {...props} {...data} saving={saving} setSaving={setSaving}/> :
				<>
					<Status error={error} loading={!data}/>
					{error && <button onClick={() => retry(n => n + 1)}>Retry</button>}
					<button onClick={close}>Cancel</button>
				</>}
		</fieldset>
	</dialog>;
}

function PairEditor({target, links, owner, action, kind, close, done, saving, setSaving}: DialogProps & {
	target: Tag; links: DirectTagRelationships; saving: boolean; setSaving: (value: boolean) => void;
}) {
	const {client} = useArchive();
	const rule = relationships[kind];
	const adding = action === 'Add';
	const {rows, total, pagination, data, error} = useEdgePage(links, [rule.incoming, rule.outgoing]);
	const [pending, setPending] = useState<Pair[]>([]);
	const [left, setLeft] = useState(kind === 'Alias' ? target.tag_text : '');
	const [right, setRight] = useState(kind === 'Alias' ? '' : target.tag_text);
	const [failure, fail] = useState('');
	const selected = new Set(pending.map(pairKey));
	const existing = rows.map(({field, id}) => orient(field, target, {
		tag_id: id, tag_text: data?.get(id) ?? '#' + id,
	}));
	const sources = splitTags(left);
	const destinations = splitTags(right);
	const hasDraft = adding && sources.length > 0 && destinations.length > 0;
	const incomplete = adding && !hasDraft && (sources.length > 0 || destinations.length > 0);

	function toggle(pair: Pair) {
		const key = pairKey(pair);
		fail('');
		setPending(selected.has(key) ? pending.filter(row => pairKey(row) !== key) : [...pending, pair]);
	}

	async function draftPairs() {
		if (sources.length > 1 && destinations.length > 1) throw Error('Use a single tag on one side of each group.');
		if (kind === 'Alias' && destinations.length > 1) throw Error('Choose one final tag for the aliases on the left.');
		const names = [...sources, ...destinations];
		const ids = await client.lookupTags(names.map(tagParts));
		const tags = names.map((tag_text, index) => {
			const tag_id = tag_text === target.tag_text ? target.tag_id : ids[index];
			if (!tag_id) throw Error('Unknown tag “' + tag_text + '”. Check the spelling or select an existing tag.');
			return {tag_id, tag_text};
		});
		const pairs = new Map(pending.map(pair => [pairKey(pair), pair]));
		const rightTags = tags.slice(sources.length);
		for (const left of tags.slice(0, sources.length)) {
			for (const right of rightTags) {
				if (left.tag_id === right.tag_id) throw Error(left.tag_text + ' cannot be related to itself.');
				if ((right.tag_id === target.tag_id && links[rule.incoming].includes(left.tag_id)) ||
					(left.tag_id === target.tag_id && links[rule.outgoing].includes(right.tag_id))) {
					throw Error(left.tag_text + ' and ' + right.tag_text + ' are already linked.');
				}
				pairs.set(pairKey({left, right}), {left, right});
			}
		}
		return [...pairs.values()];
	}

	async function submit(step: 'stage' | 'apply') {
		if (saving) return;
		setSaving(true);
		fail('');
		try {
			const pairs = hasDraft ? await draftPairs() : pending;
			if (step === 'stage') {
				setPending(pairs);
				setLeft('');
				setRight('');
				return;
			}
			if (adding) await addRelationships(client, owner, kind, pairs);
			else await client.editRelationships(owner, 'remove', batch(kind, pairs));
			done();
		} catch (e) {
			fail(message(e));
		} finally {
			setSaving(false);
		}
	}

	function row(pair: Pair, draft: boolean) {
		const key = pairKey(pair);
		const marked = selected.has(key);
		return <tr key={key} className={marked ? 'pending-pair' : undefined}>
			<td>{pair.left.tag_text}</td>
			<td>{pair.right.tag_text}</td>
			<td>{draft || !adding ?
				<button onClick={() => toggle(pair)}>{marked ? 'Undo' : 'Remove'}</button> : <small>Saved</small>}</td>
		</tr>;
	}

	return <>
		<div className="rule-heading">
			<strong>{total} saved · {pending.length} to {action.toLowerCase()}</strong>
			<button disabled={!pending.length} onClick={() => {
				setPending([]);
				fail('');
			}}>Clear changes
			</button>
		</div>
		{pagination}
		<Status error={error} loading={!data && total > 0}/>
		<div className="pair-table">
			<table aria-label={kind + ' relationships'}>
				<thead>
				<tr>
					<th>{rule.left}</th>
					<th>{rule.right}</th>
					<th>Change</th>
				</tr>
				</thead>
				<tbody>
				{adding && pending.map(pair => row(pair, true))}
				{existing.map(pair => row(pair, false))}
				</tbody>
			</table>
			{!total && !pending.length && <p className="empty">No direct relationships for this tag.</p>}
		</div>
		{adding && <>
            <div className="rule-heading">
                <small>{kind === 'Alias' ? 'Enter multiple aliases on the left and one final tag on the right.' :
					'Use one tag on one side and one or more on the other.'} Separate tags with commas or new
                    lines.</small>
                <button disabled={!hasDraft} onClick={() => submit('stage')}>Add to list</button>
            </div>
            <div className="pair-inputs">
                <PairInput label={rule.left} value={left} domain={owner.tag_domain_id} change={value => {
					setLeft(value);
					fail('');
				}}/>
                <button aria-label="Swap tags" title="Swap tags" onClick={() => {
					setLeft(right);
					setRight(left);
					fail('');
				}}>⇄
                </button>
                <PairInput label={rule.right} value={right} domain={owner.tag_domain_id} change={value => {
					setRight(value);
					fail('');
				}}/>
            </div>
        </>}
		<div className="relationship-actions">
			{failure && <p role="alert">{failure}</p>}
			{incomplete && pending.length > 0 &&
                <p role="status">Complete or clear the unfinished pair before applying.</p>}
			<button className="primary" disabled={incomplete || (!pending.length && !hasDraft)}
					onClick={() => submit('apply')}>{saving ? 'Saving…' : 'Apply'}</button>
			<button onClick={close}>Cancel</button>
		</div>
	</>;
}
