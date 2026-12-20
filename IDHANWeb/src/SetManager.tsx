import {useState, type ReactNode} from 'react';
import type {RelationshipOwner, RelationshipSet} from '@idhan/client';
import {message, Status, useArchive, useLoad} from './ui';

type SetControls = {
	setSaving: (value: boolean) => void;
};

function Assignment({set, setSaving}: SetControls & { set: RelationshipSet }) {
	const {client, domains} = useArchive();
	const [revision, reload] = useState(0);
	const [draft, setDraft] = useState(new Map<number, boolean>());
	const [failures, setFailures] = useState(new Map<number, string>());
	const [applying, setApplying] = useState(false);
	const ids = domains.map(d => d.tag_domain_id);
	const {data, error} = useLoad(JSON.stringify([ids, revision]), async signal => {
		const applied = new Map<number, boolean>();
		for (let i = 0; i < ids.length; i += 6) {
			signal.throwIfAborted();
			await Promise.all(ids.slice(i, i + 6).map(async id => {
				const sets = await client.relationshipSets(id, signal);
				const current = sets.find(row => row.set_id === set.set_id);
				if (!current) throw Error('Set unavailable. Refresh to reload sets.');
				applied.set(id, current.applied ?? current.subscribed);
			}));
		}
		return applied;
	});
	if (!domains.length) return null;
	const changed = domains.filter(({tag_domain_id: id}) =>
		data && draft.has(id) && draft.get(id) !== data.get(id));

	function toggle(id: number, checked: boolean) {
		setDraft(new Map(draft).set(id, checked));
		const remaining = new Map(failures);
		remaining.delete(id);
		setFailures(remaining);
	}

	async function apply() {
		if (!changed.length || applying) return;
		setSaving(true);
		setApplying(true);
		const failed = new Map<number, string>();
		const pending = new Map<number, boolean>();
		for (const {tag_domain_id: id} of changed) {
			const checked = draft.get(id)!;
			try {
				if (checked) await client.addDomainSets(id, [set.set_id]);
				else await client.removeDomainSets(id, [set.set_id]);
			} catch (e) {
				failed.set(id, message(e));
				pending.set(id, checked);
			}
		}
		setFailures(failed);
		setDraft(pending);
		reload(n => n + 1);
		setApplying(false);
		setSaving(false);
	}

	return <div className="rule-assignments" role="group" aria-label="Tag domains">
		<div className="row">
			<strong>Tag domains</strong>
			<button className="primary" disabled={!changed.length || applying} onClick={apply}>
				{applying ? 'Applying…' : 'Apply'}
			</button>
			{!!changed.length && <small>{changed.length} pending</small>}
			<Status error={error} loading={!data}/>
			{error && <button onClick={() => reload(n => n + 1)}>Retry</button>}
		</div>
		{data && <div className="rule-domains">
			{domains.map(({tag_domain_id: id, domain_name}) =>
				<label key={id}>
					<input type="checkbox" checked={draft.get(id) ?? data.get(id)}
						   onChange={e => toggle(id, e.target.checked)}/>
					{domain_name}
					{failures.has(id) && <span role="alert"> · {failures.get(id)}</span>}
				</label>)}
        </div>}
	</div>;
}

export function SetManager({children, setSaving}: SetControls & {
	children: (owner: RelationshipOwner, name: string) => ReactNode;
}) {
	const {client} = useArchive();
	const [selected, select] = useState<number>();
	const [revision, reload] = useState(0);
	const [failure, fail] = useState('');
	const [action, edit] = useState<'Create' | 'Rename'>();
	const [name, setName] = useState('');
	const {data, error} = useLoad(String(revision), signal => client.relationshipSets(undefined, signal));
	const active = data?.find(set => set.set_id === selected) ?? data?.[0];

	function start(next?: typeof action) {
		edit(next);
		setName(next === 'Rename' && active ? active.name : '');
		fail('');
	}

	async function update(operation: 'Create' | 'Rename' | 'Delete') {
		if (operation === 'Delete' && !confirm(`Delete “${active?.name}” and all its relationships?`)) return;
		setSaving(true);
		fail('');
		try {
			if (operation === 'Create') select((await client.createRelationshipSet(name.trim())).set_id);
			else if (active) {
				if (operation === 'Rename') select((await client.renameRelationshipSet(active.set_id, name.trim())).set_id);
				else {
					await client.deleteRelationshipSet(active.set_id);
					select(undefined);
				}
			}
			start();
			reload(n => n + 1);
		} catch (e) {
			fail(message(e));
		} finally {
			setSaving(false);
		}
	}

	return <>
		<div className="rule-toolbar">
			<Status error={error} loading={!data}/>
			{error && <button onClick={() => reload(n => n + 1)}>Retry</button>}
			{active && <label>Relationship set
                <select value={active.set_id} disabled={!!action} onChange={e => {
					select(Number(e.target.value));
					fail('');
				}}>
					{data?.map(set => <option key={set.set_id} value={set.set_id}>{set.name}</option>)}
                </select>
            </label>}
			{data && (action ? <form className="row" onSubmit={e => {
				e.preventDefault();
				if (name.trim()) void update(action);
			}}>
				<input autoFocus aria-label="Set name" placeholder="Set name" value={name}
					   onChange={e => setName(e.target.value)}/>
				<button className="primary" disabled={!name.trim()}>{action} set</button>
				<button type="button" onClick={() => start()}>Cancel</button>
			</form> : <div className="row">
				<button onClick={() => start('Create')}>New set</button>
				{active && <>
                    <button onClick={() => start('Rename')}>Rename</button>
                    <button onClick={() => update('Delete')}>Delete set</button>
                </>}
			</div>)}
			{failure && <span role="alert">{failure}</span>}
			{!active && data && <small>Create a set to share relationships across domains.</small>}
		</div>
		{active && <>
            <Assignment key={active.set_id} set={active} setSaving={setSaving}/>
            <small className="rule-notice">Edits affect every domain using this set. Tag searches cover all
                domains.</small>
			{children({set_id: active.set_id}, active.name)}
        </>}
	</>;
}
