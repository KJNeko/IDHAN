import {useState} from 'react';
import type {
	ScheduledGroup,
	ScheduledSubscription,
	SubscriptionState,
	SubscriptionGroupSettings,
	SubscriptionRecommendation,
	GroupSettingsChange,
} from '@idhan/client';
import {Action, Status, useArchive, useLoad} from './ui';
import './Subscriptions.css';

// The server includes settings and run details in the schedule snapshot.
// Older servers can return only the fields guaranteed by schedule().
type Group = ScheduledGroup & Partial<SubscriptionGroupSettings>;
type Job = ScheduledSubscription & Partial<SubscriptionState>;
type Changed = (notice: string) => void;

function description(parameters: SubscriptionState['parameters']) {
	return Object.entries(parameters)
	.map(([key, value]) => key + ' = ' + value)
	.join(' · ');
}

function timing(job: Job) {
	if (job.active) return 'Running';
	if (!job.enabled) return 'Disabled';
	if (job.dead) return 'Inactive';
	if (job.pending) return 'Queued';
	return 'Scheduled';
}

function timestamp(time?: number | null) {
	if (!time) return '—';
	return new Date(time * 1000).toLocaleString(undefined, {
		month: 'short',
		day: 'numeric',
		hour: '2-digit',
		minute: '2-digit',
	});
}

function Records({ids}: { ids: number[] }) {
	const {open} = useArchive();
	return (
		<div className="row">
			{ids.map((id) => (
				<button key={id} onClick={() => open(id)}>
					#{id}
				</button>
			))}
		</div>
	);
}

function Latest({id}: { id: number }) {
	const {client} = useArchive();
	const {data, error} = useLoad(String(id), (s) => client.subscriptionApi.records(id, {limit: 40}, s));
	return (
		<>
			<Status error={error} loading={!data} empty={!data?.length && 'No records yet.'}/>
			{data && <Records ids={data.toReversed()}/>}
		</>
	);
}

function Subscription({job, changed, paused}: { job: Job; changed: Changed; paused: boolean }) {
	const {client} = useArchive();
	const [visible, show] = useState(false);
	return (
		<>
			<tr>
				<td>#{job.id}</td>
				<td>
					{(job.parameters && description(job.parameters)) || '—'}
					{job.last_error && <div role="alert">{job.last_error}</div>}
				</td>
				<td>{paused && !job.active ? 'Paused' : timing(job)}</td>
				<td>{timestamp(job.last_finished_at)}</td>
				<td>{paused || job.dead || !job.enabled ? '—' : timestamp(job.next_run_at)}</td>
				<td>{job.last_imported_count ?? '—'}</td>
				<td>
					<button
						aria-label={'Records for subscription ' + job.id}
						aria-expanded={visible}
						onClick={() => show(!visible)}
					>
						{visible ? 'Hide' : (job.record_count ?? 'View')}
					</button>
				</td>
				<td>
					{!job.active && !job.pending && (
						<Action
							run={async () => {
								await client.subscriptionApi.run(job.id);
								changed('Run requested for #' + job.id);
							}}
						>
							Run now
						</Action>
					)}
				</td>
			</tr>
			{visible && (
				<tr>
					<td colSpan={8}>
						<Latest id={job.id}/>
					</td>
				</tr>
			)}
		</>
	);
}

const settings = [
	['interval_seconds', 'Fallback interval (s)', 60, 31536000],
	['min_interval_seconds', 'Shortest interval (s)', 60, 31536000],
	['max_interval_seconds', 'Longest interval (s)', 60, 31536000],
	['max_running', 'Concurrent runs', 1, 100],
	['idle_seconds', 'Idle after run (s)', 0, 31536000],
	['target_files_per_check', 'Target files per check', 1, 2147483647],
] as const;

function GroupEditor({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [change, set] = useState<GroupSettingsChange>({});
	return (
		<div className="subscription-entry">
			<div className="subscription-fields">
				<label>
					Group name
					<input value={change.name ?? group.name} onChange={(e) => set({...change, name: e.target.value})}/>
				</label>
				{settings.map(
					([key, label, min, max]) =>
						group[key] !== undefined && (
							<label key={key}>
								{label}
								<input
									type="number"
									min={min}
									max={max}
									defaultValue={group[key]}
									onChange={(e) => set({...change, [key]: e.target.valueAsNumber})}
								/>
							</label>
						),
				)}
			</div>
			<Action
				className="primary"
				run={async () => {
					if (change.name !== undefined && !change.name.trim()) throw Error('Enter a group name.');
					for (const [key, label, min, max] of settings) {
						const n = change[key];
						if (n !== undefined && (!Number.isInteger(n) || n < min || n > max))
							throw Error(label + ' must be an integer from ' + min + ' to ' + max + '.');
					}
					if (
						(change.min_interval_seconds ?? group.min_interval_seconds ?? 0) >
						(change.max_interval_seconds ?? group.max_interval_seconds ?? Infinity)
					)
						throw Error('The shortest interval exceeds the longest.');
					if (!Object.keys(change).length) throw Error('No settings have changed.');
					await client.subscriptionApi.updateGroup(group.id, change);
					changed('Group settings saved');
				}}
			>
				Save changes
			</Action>
		</div>
	);
}

function AddSubscription({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [params, set] = useState([{name: '', value: '', numeric: false}]);
	const [enabled, enable] = useState(true);
	return (
		<div className="subscription-entry">
			{params.map((item, index) => {
				const edit = (change: Partial<typeof item>) =>
					set(params.map((p, i) => (i === index ? {...p, ...change} : p)));
				return (
					<div className="row" key={index}>
						<input
							aria-label="Parameter name"
							placeholder="Name"
							value={item.name}
							onChange={(e) => edit({name: e.target.value})}
						/>
						<input
							aria-label="Parameter value"
							placeholder="Value"
							value={item.value}
							onChange={(e) => edit({value: e.target.value})}
						/>
						<label>
							<input type="checkbox" checked={item.numeric}
							       onChange={(e) => edit({numeric: e.target.checked})}/>{' '}
							Number
						</label>
						<button aria-label="Remove parameter" onClick={() => set(params.filter((_, i) => index !== i))}>
							×
						</button>
					</div>
				);
			})}
			<div className="row">
				<button onClick={() => set([...params, {name: '', value: '', numeric: false}])}>+ Parameter</button>
				<label>
					<input type="checkbox" checked={enabled} onChange={(e) => enable(e.target.checked)}/> Enabled
				</label>
				<Action
					className="primary"
					run={async () => {
						const values = params.map(({name, value, numeric}) => {
							if (!name.trim() || !value.trim()) throw Error('Complete or remove blank parameters.');
							if (numeric && !Number.isSafeInteger(Number(value))) throw Error('Enter a whole number.');
							return [name.trim(), numeric ? Number(value) : value] as const;
						});
						const parameters = Object.fromEntries(values);
						if (Object.keys(parameters).length !== values.length) throw Error('Parameter names must be unique.');
						await client.subscriptionApi.add(group.id, parameters, enabled);
						changed('Subscription added to ' + group.name);
					}}
				>
					Add subscription
				</Action>
			</div>
		</div>
	);
}

function ScheduleGroup({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [panel, toggle] = useState('');
	const [expanded, expand] = useState(true);
	const [term, filter] = useState('');
	const jobs = group.items.filter((j: Job) =>
		('#' + j.id + ' ' + description(j.parameters ?? {})).toLowerCase().includes(term.trim().toLowerCase()),
	);
	return (
		<section>
			<div className="row subscription-group">
				<button aria-expanded={expanded} onClick={() => expand(!expanded)}>
					{expanded ? '−' : '+'} {group.name} ({group.items.length})
				</button>
				<small>
					{[group.generator, group.site_id, group.enabled === false ? 'Paused' : ''].filter(Boolean).join(' / ')}
				</small>
				{expanded && group.items.length > 8 && (
					<input
						aria-label="Filter subscriptions"
						type="search"
						placeholder="Filter ID or parameters"
						value={term}
						onChange={(e) => filter(e.target.value)}
					/>
				)}
				{group.enabled !== undefined && (
					<Action
						run={async () => {
							await client.subscriptionApi.updateGroup(group.id, {enabled: !group.enabled});
							changed(group.enabled ? 'Group paused' : 'Group resumed');
						}}
					>
						{group.enabled ? 'Pause' : 'Resume'}
					</Action>
				)}
				{['Settings', 'Add subscription'].map((p) => (
					<button key={p} aria-expanded={panel === p} onClick={() => toggle(panel === p ? '' : p)}>
						{p}
					</button>
				))}
			</div>
			{panel === 'Settings' && <GroupEditor group={group} changed={changed}/>}
			{panel === 'Add subscription' && <AddSubscription group={group} changed={changed}/>}
			{expanded &&
				(jobs.length ? (
					<div className="subscription-scroll">
						<table>
							<thead>
							<tr>
								<th>ID</th>
								<th>Parameters</th>
								<th>State</th>
								<th>Last run</th>
								<th>Next check</th>
								<th>Imported</th>
								<th>Records</th>
								<th>Action</th>
							</tr>
							</thead>
							<tbody>
							{jobs.map((job) => (
								<Subscription key={job.id} job={job} changed={changed}
								              paused={group.enabled === false}/>
							))}
							</tbody>
						</table>
					</div>
				) : (
					<p>{term ? 'No matching subscriptions.' : 'No subscriptions.'}</p>
				))}
		</section>
	);
}

function Suggestion({
						item,
						groups,
						changed,
						dismiss,
					}: {
	item: SubscriptionRecommendation;
	groups: Group[];
	changed: Changed;
	dismiss: () => void;
}) {
	const {client} = useArchive();
	const matches = groups.filter(
		(g) => g.generator === item.generator && (!g.site_id || g.site_id === item.site_id),
	);
	const [selected, select] = useState(matches[0]?.id);
	const [visible, show] = useState(false);
	return (
		<>
			<tr>
				<td>{item.label || description(item.parameters) || item.generator}</td>
				<td>{item.generator}</td>
				<td>{item.site_id}</td>
				<td>
					<button aria-expanded={visible} onClick={() => show(!visible)}>
						{item.record_ids.length} sources
					</button>
				</td>
				<td>
					<div className="row">
						{matches.length ? (
							<>
								<select aria-label="Destination group" value={selected}
								        onChange={(e) => select(+e.target.value)}>
									{matches.map((g) => (
										<option key={g.id} value={g.id}>
											{g.name}
										</option>
									))}
								</select>
								<Action
									className="primary"
									run={async () => {
										if (selected !== undefined) {
											await client.subscriptionApi.add(selected, item.parameters);
											changed('Subscription added');
										}
									}}
								>
									Subscribe
								</Action>
							</>
						) : (
							<small>No compatible group</small>
						)}
						<Action
							run={async () => {
								await client.subscriptionApi.setRecommendationDisabled(item.id, true);
								dismiss();
							}}
						>
							Dismiss
						</Action>
					</div>
				</td>
			</tr>
			{visible && (
				<tr>
					<td colSpan={5}>
						<Records ids={item.record_ids}/>
					</td>
				</tr>
			)}
		</>
	);
}

function Suggestions({groups, changed}: { groups: Group[]; changed: Changed }) {
	const {client} = useArchive();
	const {data, error} = useLoad('', (s) => client.subscriptionApi.recommendations({}, s));
	const [hidden, hide] = useState<number[]>([]);
	const visible = data?.filter((item) => !hidden.includes(item.id));
	return (
		<>
			{hidden.length > 0 && (
				<Action
					run={async () => {
						const id = hidden.at(-1)!;
						await client.subscriptionApi.setRecommendationDisabled(id, false);
						hide((h) => h.filter((n) => n !== id));
					}}
				>
					Undo last dismissal
				</Action>
			)}
			<Status error={error} loading={!visible} empty={!visible?.length && 'No recommendations right now.'}/>
			{visible && visible.length > 0 && (
				<div className="subscription-scroll">
					<table>
						<thead>
						<tr>
							<th>Suggested subscription</th>
							<th>Generator</th>
							<th>Site</th>
							<th>Sources</th>
							<th>Destination / action</th>
						</tr>
						</thead>
						<tbody>
						{visible.map((item) => (
							<Suggestion
								key={item.id}
								item={item}
								groups={groups}
								changed={changed}
								dismiss={() => hide((h) => [...h, item.id])}
							/>
						))}
						</tbody>
					</table>
				</div>
			)}
		</>
	);
}

export function Subscriptions({rev = 0}: { rev?: number }) {
	const {client} = useArchive();
	const [recommend, show] = useState(false);
	const [revision, refresh] = useState(0);
	const [notice, announce] = useState('');
	const {data, error} = useLoad(rev + '-' + revision, (s) => client.subscriptionApi.schedule(s));

	function changed(text: string) {
		announce(text);
		refresh((n) => n + 1);
	}

	return (
		<div className="subscriptions">
			<div className="row">
				<button aria-pressed={!recommend} onClick={() => show(false)}>
					Schedule
				</button>
				<button aria-pressed={recommend} onClick={() => show(true)}>
					Recommendations
				</button>
				{notice && <small role="status">{notice}</small>}
			</div>
			<Status
				error={error}
				loading={!data}
				empty={!recommend && !data?.length && 'No subscription groups.'}
			/>
			{data &&
				(recommend ? (
					<Suggestions groups={data} changed={changed}/>
				) : (
					data.map((g) => <ScheduleGroup key={g.id} group={g} changed={changed}/>)
				))}
		</div>
	);
}
