import {useMemo, useState} from 'react';
import {IDHANApiError, IDHANLibrary, type RelationshipSet, type RelationshipStep} from '@idhan/client';
import {Status, useArchive, useLoad} from './ui';
import './Relationships.css';

type Tag = { tag_id: number; tag_text: string };
const related = (step: RelationshipStep): Tag => ({tag_id: step.related_id, tag_text: step.related_text});

// React Fast Refresh preserves the signed-in client even when its class changes.
// Use the current HTTP implementation without opening a second event stream.
function useRelationshipClient() {
	const {client} = useArchive();
	return useMemo(() => new IDHANLibrary({host: client.host, api_key: client.api_key ?? ''}),
		[client.host, client.api_key, IDHANLibrary]);
}

function Lookup({choose, focus}: { choose: (tag: Tag) => void; focus?: Tag }) {
	const {client} = useArchive();
	const [term, setTerm] = useState('');
	const {data, error} = useLoad(term, async (signal) => {
		if (!term.trim()) return [];
		await new Promise(resolve => setTimeout(resolve, 220));
		signal.throwIfAborted();
		return client.autocomplete(term.trim(), {limit: 24, include_unused: true}, signal);
	});
	return <>
		<h2>Find a tag</h2>
		<p className="rule-hint">All domains · Record counts across the library</p>
		<input type="search" placeholder="Search tags…" aria-label="Find a tag"
			   value={term} onChange={e => setTerm(e.target.value)}
			   onKeyDown={e => {
				   if (e.key === 'Enter' && data?.[0]) choose(data[0]);
			   }}/>
		<Status error={error} loading={!data} empty={term.trim() && !data?.length && 'No matching tags'}/>
		<div className="rule-matches">{data?.map(t =>
			<button className="match" aria-pressed={t.tag_id === focus?.tag_id} key={t.tag_id}
			        onClick={() => choose(t)}>
				<span>{t.tag_text}</span><small>{t.count.toLocaleString()}</small>
			</button>)}</div>
	</>;
}

function Edge({step, choose}: { step: RelationshipStep; choose: (tag: Tag) => void }) {
	const label = {alias: 'aliases to', parent: 'adds parent', suppresses: 'suppresses', visible: '', removed: ''};
	return <div className={'rule-edge ' + step.kind}>
		<button onClick={() => choose(step)}>{step.tag_text}</button>
		<span>{label[step.kind]} →</span>
		<button onClick={() => choose(related(step))}>{step.related_text}</button>
	</div>;
}

type Selection = { tag_domain_id: number; set_ids: number[] };
type InspectProps = { selection: Selection; choose: (t: Tag) => void; rev: number };

// Older servers return IDs without rule sources. Resolve only the visible page.
async function domainEdges(client: IDHANLibrary, domain: number, focus: Tag, offset: number, signal: AbortSignal) {
	const raw = await client.tagRelationships(domain, focus.tag_id, signal);
	const links = [
		['aliases', 'alias', false], ['aliased', 'alias', true],
		['parents', 'parent', false], ['children', 'parent', true],
		['older_siblings', 'suppresses', true], ['younger_siblings', 'suppresses', false],
	] as const;
	const edges = links.flatMap(([field, kind, incoming]) =>
		raw[field].map(id => ({id, kind, incoming})));
	const page = edges.slice(offset, offset + 24);
	const rows: RelationshipStep[] = [];
	for (let i = 0; i < page.length; i += 6) {
		signal.throwIfAborted();
		rows.push(...await Promise.all(page.slice(i, i + 6).map(async ({id, kind, incoming}) => {
			let text = '#' + id;
			try {
				const info = await client.tagInfo(id, signal);
				text = [info.namespace.text, info.subtag.text].filter(Boolean).join(':');
			} catch {
				signal.throwIfAborted();
			}
			const other = {tag_id: id, tag_text: text};
			const [from, to] = incoming ? [other, focus] : [focus, other];
			return {
				kind, tag_id: from.tag_id, tag_text: from.tag_text,
				related_id: to.tag_id, related_text: to.tag_text, set_id: 0
			};
		})));
	}
	return {rows, more: edges.length > offset + 24};
}

function Inspector({selection, choose, rev, focus, sets}: InspectProps & { focus: Tag; sets?: RelationshipSet[] }) {
	const client = useRelationshipClient();
	const [offset, changePage] = useState(0);
	const size = sets ? 500 : 24;
	const {data, error} = useLoad(JSON.stringify([selection, focus.tag_id, rev, offset, size]), async signal => {
		if (!sets) return domainEdges(client, selection.tag_domain_id, focus, offset, signal);
		const rows = await client.previewRelationships({
			...selection,
			tag_ids: [focus.tag_id],
			inspect: true,
			offset
		}, signal);
		return {rows: rows.slice(0, size), more: rows.length > size};
	});
	const categories = [
		['alias', 'Aliases to', 'Aliases for this tag'],
		['parent', 'Parents', 'Children'],
		['suppresses', 'Suppresses', 'Suppressed by'],
	] as const;
	return <>
		{(offset > 0 || data?.more) && <div className="rule-heading">
            <button disabled={!offset} onClick={() => changePage(offset - size)}>Previous</button>
			{data && data.rows.length > 0 && <small>Relationships {offset + 1}–{offset + data.rows.length}</small>}
            <button disabled={!data?.more} onClick={() => changePage(offset + size)}>Next</button>
        </div>}
		<Status error={error} loading={!data}
		        empty={!data?.rows.length && 'No direct relationships for this tag in this domain.'}/>
		{data && categories.flatMap(([kind, outgoing, incoming]) => [outgoing, incoming].map(label => {
			const edges = data.rows.filter(s => s.kind === kind && (s.tag_id === focus.tag_id) === (label === outgoing));
			if (!edges.length) return null;
			return <section className="rule-group" key={label}>
				<h3>{label} · {edges.length}</h3>
				{edges.map(step => {
					const other = label === outgoing ? related(step) : step;
					const source = step.set_id ? sets?.find(s => s.set_id === step.set_id)?.name : 'Domain';
					return <button className="match" key={other.tag_id + '-' + step.set_id}
					               onClick={() => choose(other)}>
						<span>{other.tag_text}</span>{sets && <small>{source}</small>}
					</button>;
				})}
			</section>;
		}))}
	</>;
}

function Comparison({selection, choose, rev, ids, visible}: InspectProps & { ids: number[]; visible: Tag[] }) {
	const client = useRelationshipClient();
	const {data, error} = useLoad(JSON.stringify([selection, ids, rev]), signal =>
		client.previewRelationships({...selection, tag_ids: ids}, signal));
	if (!data) return <Status error={error && 'Comparison with applied sets failed. ' + error} loading/>;
	const appliedStage = selection.set_ids.length > 0 && data.some(s => s.stage !== undefined);
	const baseline = data.filter(s => s.kind === 'visible' && (!appliedStage || s.stage === 'sets'));
	const added = visible.filter(t => !baseline.some(b => b.tag_id === t.tag_id));
	const lost = baseline.filter(b => !visible.some(t => t.tag_id === b.tag_id));
	return <>
		<h3>Compared with applied sets</h3>
		<div className="row">
			{added.map(t => <button className="rule-gain" key={t.tag_id}
			                        onClick={() => choose(t)}>+ {t.tag_text}</button>)}
			{lost.map(t => <button className="rule-loss" key={t.tag_id}
			                       onClick={() => choose(t)}>− {t.tag_text}</button>)}
			{!added.length && !lost.length && <small>Same visible tags</small>}
		</div>
	</>;
}

function Results({selection, choose, rev, ids, applied}: InspectProps & { ids: number[]; applied: number[] }) {
	const client = useRelationshipClient();
	const {data, error} = useLoad(JSON.stringify([selection, ids, rev]), signal =>
		client.previewRelationships({...selection, tag_ids: ids}, signal));
	if (!data) return <Status error={error} loading/>;
	const staged = selection.set_ids.length > 0 && data.some(s => s.stage !== undefined);
	const domain = data.filter(s => s.stage === 'domain');
	const final = staged ? data.filter(s => s.stage === 'sets') : data;
	const visible = final.filter(s => s.kind === 'visible');
	return <div aria-live="polite">
		{staged && <StageResults title="After domain rules" steps={domain} choose={choose}/>}
		<StageResults title={staged ? 'After relationship sets' : 'Visible tags'} steps={final} choose={choose}/>
		{selection.set_ids.join() !== applied.join() && <Comparison
            selection={{...selection, set_ids: applied}} {...{choose, rev, ids, visible}}/>}
	</div>;
}

function StageResults({title, steps, choose}: { title: string; steps: RelationshipStep[]; choose: (t: Tag) => void }) {
	const visible = steps.filter(s => s.kind === 'visible');
	const removed = steps.filter(s => s.kind === 'removed');
	return <section>
		<h3>{title} · {visible.length}</h3>
		<div className="row rule-visible">{visible.map(s =>
			<button key={s.tag_id} onClick={() => choose(s)}>{s.tag_text}</button>)}</div>
		{removed.length > 0 && <>
            <h3>Removed · {removed.length}</h3>
			{removed.map(s => <div className="rule-removed" key={s.tag_id}>
				<button onClick={() => choose(s)}>{s.tag_text}</button>
				<small>{steps.some(r => r.kind === 'suppresses' && r.related_id === s.tag_id)
					? 'Suppressed' : 'No surviving child'}</small>
			</div>)}
        </>}
		{(['alias', 'parent', 'suppresses'] as const).map((kind, i) => {
			const edges = steps.filter(s => s.kind === kind);
			return edges.length > 0 && <section key={kind} className="rule-group">
                <h3>{['Aliases', 'Parent candidates', 'Suppression'][i]}</h3>
				{edges.map(s => <Edge key={s.tag_id + '-' + s.related_id} step={s} choose={choose}/>)}
            </section>;
		})}
		{steps.length === visible.length && <p>No rules changed these tags.</p>}
	</section>;
}

export function Relationships({rev}: { rev: number }) {
	const {domains, search} = useArchive();
	const [selected, select] = useState<number>();
	const [history, setHistory] = useState<Tag[]>([]);
	const [pinned, pin] = useState<Tag[]>([]);
	const [choices, setChoices] = useState<Record<number, number[] | undefined>>({});
	const active = domains.find(d => d.tag_domain_id === selected) ?? domains[0];
	const focus = history.at(-1);
	const choose = (tag: Tag) => {
		if (tag.tag_id !== focus?.tag_id) setHistory([...history, tag]);
	};
	const id = active?.tag_domain_id;
	const inputs = focus && !pinned.some(t => t.tag_id === focus.tag_id) ? [...pinned, focus] : pinned;
	return <div className="rule-workspace">
		<aside className="rule-panel">
			<Lookup choose={choose} focus={focus}/>
		</aside>
		<div className="rule-domains">
			<div className="domain-tabs" role="tablist" aria-label="Tag domains">
				{domains.map(({tag_domain_id, domain_name}, index) =>
					<button key={tag_domain_id} role="tab" id={'domain-tab-' + tag_domain_id}
							aria-controls={'domain-panel-' + tag_domain_id} aria-selected={tag_domain_id === id}
							tabIndex={tag_domain_id === id ? 0 : -1} onClick={() => select(tag_domain_id)}
							onKeyDown={event => {
								const next: Record<string, number> = {
									ArrowLeft: index - 1, ArrowRight: index + 1, Home: 0, End: domains.length - 1,
								};
								const pos = next[event.key];
								if (pos === undefined) return;
								event.preventDefault();
								const target = domains[(pos + domains.length) % domains.length];
								if (target) {
									select(target.tag_domain_id);
									document.getElementById('domain-tab-' + target.tag_domain_id)?.focus();
								}
							}}>{domain_name}</button>)}
			</div>
			{!active && <Status empty="No tag domains available."/>}
			{domains.map(d => <div key={d.tag_domain_id} role="tabpanel" id={'domain-panel-' + d.tag_domain_id}
								   aria-labelledby={'domain-tab-' + d.tag_domain_id} hidden={d.tag_domain_id !== id}>
				{d.tag_domain_id === id && <DomainPanel id={id} name={d.domain_name} rev={rev}
                                                        choose={choose} focus={focus} inputs={inputs}
                                                        custom={choices[id]}
                                                        change={value => setChoices({...choices, [id]: value})}
                                                        back={history.length > 1 ? () => setHistory(history.slice(0, -1)) : undefined}
                                                        search={search} pinned={pinned} pin={pin}/>}
			</div>)}
		</div>
	</div>;
}

type PanelProps = {
	id: number; name: string; rev: number; focus?: Tag; choose: (t: Tag) => void;
	inputs: Tag[]; pinned: Tag[]; pin: (tags: Tag[]) => void; back?: () => void;
	custom?: number[]; change: (value?: number[]) => void; search: (text: string) => void;
};

function DomainPanel({id, name, rev, focus, choose, inputs, pinned, pin, back, custom, change, search}: PanelProps) {
	const client = useRelationshipClient();
	const [run, setRun] = useState('');
	const [attempt, retry] = useState(0);
	const [reload, refresh] = useState(0);
	const {data: sets, error} = useLoad(JSON.stringify([id, rev, reload]), async signal => {
		try {
			return await client.relationshipSets(id, signal);
		} catch (e) {
			if (e instanceof IDHANApiError && e.status === 404) return null;
			throw e;
		}
	});
	const applied = sets?.filter(s => s.applied ?? s.subscribed).map(s => s.set_id) ?? [];
	const selected = custom === undefined ? applied : sets?.filter(s => custom.includes(s.set_id)).map(s => s.set_id) ?? [];
	const selection = {tag_domain_id: id, set_ids: selected};
	const ids = inputs.map(t => t.tag_id);
	const key = JSON.stringify([selection, ids, rev]);
	const kept = pinned.some(t => t.tag_id === focus?.tag_id);
	return <div className="rule-columns">
		<section className="rule-panel">
			<h2>Relationships in {name}</h2>
			{focus ? <>
				<div className="rule-heading">
					{back && <button onClick={back}>← Back</button>}
					<strong>{focus.tag_text}</strong>
					<button onClick={() => search(focus.tag_text)}>Search library</button>
				</div>
				<p className="rule-hint">Direct rules in this domain. Select a related tag to follow it.</p>
				<Inspector key={[id, rev, focus.tag_id, ...applied, Boolean(sets)].join()}
						   selection={{tag_domain_id: id, set_ids: applied}} sets={sets ?? undefined} {...{
					choose,
					rev,
					focus
				}}/>
			</> : <p className="empty">Select a tag to see its relationships.</p>}
		</section>
		<section className="rule-panel">
			<h2>Test tags <small>Optional</small></h2>
			{sets === null || error ? <div>
				{sets === null ?
					<p className="rule-hint">Previews are unavailable on this server. You can still browse direct
						relationships.</p> :
					<p role="alert">Could not load relationship sets. {error}</p>}
				<button onClick={() => refresh(n => n + 1)}>Retry</button>
			</div> : !sets ? <Status loading/> : !focus ?
				<p className="empty">Select a tag to preview which tags would appear on a record.</p> : <>
					<p className="rule-hint">Preview only. Keep a tag to test it alongside the next tag you select.</p>
					<div className="row rule-inputs">
						{pinned.map(t => <button key={t.tag_id} aria-label={'Stop keeping ' + t.tag_text}
												 onClick={() => pin(pinned.filter(i => i.tag_id !== t.tag_id))}>{t.tag_text} ×</button>)}
						{!kept && <strong>{focus.tag_text}</strong>}
					</div>
					{!kept && <button disabled={pinned.length >= 63}
                                      onClick={() => pin(inputs)}>Keep {focus.tag_text}</button>}
					{pinned.length > 0 && <button onClick={() => pin([])}>Clear kept tags</button>}
					<h3>Relationship sets · {selected.length}</h3>
					<small>{sets.length ? 'Domain rules apply first. Change sets for this test only.' : 'Only domain rules are available.'}</small>
					{sets.map(s => <label key={s.set_id}>
						<input type="checkbox" checked={selected.includes(s.set_id)}
							   onChange={e => change(e.target.checked ? [...selected, s.set_id] : selected.filter(x => x !== s.set_id))}/>
						{s.name} {(s.applied ?? s.subscribed) && <small>Applied</small>}
					</label>)}
					{sets.length > 0 && <div className="row">
                        <button onClick={() => change()}>Reset to applied sets</button>
                        <button onClick={() => change([])}>Domain only</button>
                    </div>}
					<button className="primary rule-run" onClick={() => {
						setRun(key);
						retry(n => n + 1);
					}}>
						Test {ids.length} {ids.length === 1 ? 'tag' : 'tags'}
					</button>
					{key === run && <Results key={attempt} {...{selection, choose, rev, ids, applied}}/>}
				</>}
		</section>
	</div>;
}
