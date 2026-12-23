import {useEffect, useState, type ReactNode} from 'react';
import type {
	ScheduledGroup,
	ScheduledSubscription,
	SubscriptionState,
	SubscriptionGroupSettings,
	SubscriptionRecommendation,
	GroupSettingsChange,
} from '@idhan/client';
import {Action, Status, useArchive, useLoad} from './ui';
import {Media} from './Viewer';
import './Subscriptions.css';

// The server includes settings and run details in the schedule snapshot.
// Older servers can return only the fields guaranteed by schedule().
type Group = ScheduledGroup & Partial<SubscriptionGroupSettings>;
type Job = ScheduledSubscription & Partial<SubscriptionState> & { record_ids?: number[] };
type Changed = (notice: string) => void;

const previewCount = 6;
const soonSeconds = 60 * 60;

function description(parameters: SubscriptionState['parameters']) {
	return Object.entries(parameters)
	.map(([key, value]) => key + ' = ' + value)
	.join(' · ');
}

function runOrder(job: Job, now: number) {
	if (job.active) return 0;
	if (job.pending) return 1;
	if (job.enabled && !job.dead && job.next_run_at <= now + soonSeconds) return 2;
	return 3;
}

function compareRuns(a: Job, b: Job, now: number) {
	const order = runOrder(a, now);
	const difference = order - runOrder(b, now);
	if (difference) return difference;
	const byTime = order === 3
		? (b.last_finished_at ?? 0) - (a.last_finished_at ?? 0)
		: a.next_run_at - b.next_run_at;
	return byTime || a.next_run_at - b.next_run_at || a.id - b.id;
}

function timing(job: Job, paused: boolean, now: number) {
	if (job.active) return 'Running';
	if (paused) return 'Paused';
	if (!job.enabled) return 'Disabled';
	if (job.pending) return 'Queued';
	if (job.dead) return 'Inactive';
	const seconds = job.next_run_at - now;
	if (seconds <= 0) return 'Due';
	if (seconds < 3600) return 'in ' + Math.ceil(seconds / 60) + 'm';
	if (seconds < 86400) return 'in ' + Math.floor(seconds / 3600) + 'h';
	return 'in ' + Math.floor(seconds / 86400) + 'd';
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

function SubscriptionPreview({name, parameters, info, count, records, expanded, toggle, countLabel}: {
	name: string;
	parameters: SubscriptionState['parameters'];
	info: ReactNode;
	count?: number;
	records: number[];
	expanded: boolean;
	toggle: () => void;
	countLabel: string;
}) {
	const {open} = useArchive();
	return (
		<>
			<div className="subscription-heading">
				<button className="subscription-name" title={description(parameters)}
						aria-expanded={expanded} onClick={toggle}>
					{name}
				</button>
				{info}
				<button aria-label={countLabel} aria-expanded={expanded} onClick={toggle}>
					{count?.toLocaleString() ?? 'View'}
				</button>
			</div>
			<div className="subscription-previews">
				{records.map((id) => (
					<button key={id} title={'Open record #' + id} onClick={() => open(id)}>
						<Media id={id} size={128}/>
					</button>
				))}
			</div>
		</>
	);
}

function Subscription({job, changed, paused, now}: { job: Job; changed: Changed; paused: boolean; now: number }) {
	const {client, subscriptionId} = useArchive();
	const [visible, show] = useState(subscriptionId === job.id);
	const parameters = job.parameters ?? {};
	return (
		<li>
			<SubscriptionPreview
				name={String(Object.values(parameters)[0] ?? '') || '#' + job.id}
				parameters={parameters}
				info={<small title={'Next check ' + timestamp(job.next_run_at)}>{timing(job, paused, now)}</small>}
				count={job.record_count}
				countLabel={'Records for subscription ' + job.id}
				records={job.record_ids?.slice(-previewCount).reverse() ?? []}
				expanded={visible}
				toggle={() => show(!visible)}
			/>
			{job.last_error && <div role="alert">{job.last_error}</div>}
			{visible && (
				<div className="subscription-details">
					<div className="row">
						<strong>#{job.id} {description(parameters)}</strong>
						<small>Last run {timestamp(job.last_finished_at)} · Imported {job.last_imported_count ?? '—'}
							{' · '}Next
							check {paused || job.dead || !job.enabled ? '—' : timestamp(job.next_run_at)}</small>
						{!job.active && !job.pending && (
							<Action run={async () => {
								await client.subscriptionApi.run(job.id);
								changed('Run requested for #' + job.id);
							}}>Run now</Action>
						)}
					</div>
					<Latest id={job.id}/>
				</div>
			)}
		</li>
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

function SubscriptionList({jobs, changed, paused}: { jobs: Job[]; changed: Changed; paused: boolean }) {
	const [now, setNow] = useState(() => Math.floor(Date.now() / 1000));
	useEffect(() => {
		const timer = window.setInterval(() => setNow(Math.floor(Date.now() / 1000)), 60_000);
		return () => window.clearInterval(timer);
	}, []);

	return (
		<ul className="subscription-list">
			{jobs.toSorted((a, b) => compareRuns(a, b, now)).map((job) => (
				<Subscription key={job.id} job={job} changed={changed} paused={paused} now={now}/>
			))}
		</ul>
	);
}

function ScheduleGroup({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [panel, toggle] = useState('');
	const [expanded, expand] = useState(true);
	const [term, filter] = useState('');
	const query = term.trim().toLowerCase();
	const jobs = group.items.filter((job: Job) =>
		!query || Object.values(job.parameters ?? {}).some((value) => String(value).toLowerCase().includes(query)),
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
				{expanded && (
					<input
						aria-label="Search subscription parameters"
						type="search"
						placeholder="Search names or parameters"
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
					<SubscriptionList jobs={jobs} changed={changed} paused={group.enabled === false}/>
				) : (
					<p>{query ? 'No matching subscriptions.' : 'No subscriptions.'}</p>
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
	const name = item.label || String(Object.values(item.parameters)[0] ?? '') || item.generator;
	return (
		<li>
			<SubscriptionPreview
				name={name}
				parameters={item.parameters}
				info={<small title={item.generator}>{item.site_id}</small>}
				count={item.record_ids.length}
				countLabel={'Sources for ' + name}
				records={item.record_ids.slice(0, previewCount)}
				expanded={visible}
				toggle={() => show(!visible)}
			/>
			{visible && (
				<div className="subscription-details">
					<strong>{item.generator} · {description(item.parameters)}</strong>
					<Records ids={item.record_ids}/>
				</div>
			)}
			<div className="row recommendation-actions">
				{matches.length ? (
					<>
						<select aria-label={'Destination group for ' + name} value={selected}
								onChange={(e) => select(+e.target.value)}>
							{matches.map((g) => (
								<option key={g.id} value={g.id}>{g.name}</option>
							))}
						</select>
						<Action
							className="primary"
							run={async () => {
								if (selected === undefined) return;
								await client.subscriptionApi.add(selected, item.parameters);
								changed('Subscription added');
							}}
						>
							Subscribe
						</Action>
					</>
				) : (
					<small>No compatible group</small>
				)}
				<Action run={async () => {
					await client.subscriptionApi.setRecommendationDisabled(item.id, true);
					dismiss();
				}}>
					Dismiss
				</Action>
			</div>
		</li>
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
				<ul className="subscription-list">
					{visible.map((item) => (
						<Suggestion
							key={item.id}
							item={item}
							groups={groups}
							changed={changed}
							dismiss={() => hide((h) => [...h, item.id])}
						/>
					))}
				</ul>
			)}
		</>
	);
}

export function Subscriptions({rev = 0}: { rev?: number }) {
	const {client, subscriptionId, openSubscription} = useArchive();
	// Defer loading until first opened, then keep selections and undo history while collapsed.
	const [recommendations, setRecommendations] = useState<'unopened' | 'open' | 'closed'>('unopened');
	const expanded = recommendations === 'open';
	const [revision, refresh] = useState(0);
	const [notice, announce] = useState('');
	const [groupId, selectGroup] = useState<number>();
	const {
		data,
		error
	} = useLoad(rev + '-' + revision, (s) => client.subscriptionApi.groupsWithRecords(s, previewCount));
	const selected = data?.find((g) => g.id === groupId) ?? data?.[0];

	function changed(text: string) {
		announce(text);
		refresh((n) => n + 1);
	}

	const focusedGroup: Group | undefined = subscriptionId === undefined ? undefined :
		data?.find((g) => g.items.some((job) => job.id === subscriptionId));
	const focusedJob = focusedGroup?.items.find((item) => item.id === subscriptionId);

	return (
		<div className="subscriptions">
			<section className="subscription-schedule" aria-label="Subscriptions">
				{(subscriptionId !== undefined || notice) && (
					<div className="row">
						{subscriptionId !== undefined && <>
                            <button onClick={() => openSubscription()}>All subscriptions</button>
                            <strong>Subscription #{subscriptionId}</strong>
                        </>}
						{notice && <small role="status">{notice}</small>}
					</div>
				)}
				<Status error={error} loading={!data} empty={subscriptionId !== undefined
					? !focusedJob && 'Subscription no longer available.'
					: !data?.length && 'No subscription groups.'}/>
				{focusedGroup && focusedJob && (
					<>
						<div className="row subscription-group">
							<strong>{focusedGroup.name}</strong>
							<small>{[focusedGroup.generator, focusedGroup.site_id].filter(Boolean).join(' / ')}</small>
						</div>
						<SubscriptionList jobs={[focusedJob]} changed={changed}
						                  paused={focusedGroup.enabled === false}/>
					</>
				)}
				{subscriptionId === undefined && data && selected && (
					<>
						<div className="subscription-tabs" role="group" aria-label="Subscription groups">
							{data.map((g) => (
								<button key={g.id} aria-pressed={selected.id === g.id}
								        onClick={() => selectGroup(g.id)}>
									{g.name} <small>{g.items.length.toLocaleString()}</small>
								</button>
							))}
						</div>
						<ScheduleGroup key={selected.id} group={selected} changed={changed}/>
					</>
				)}
			</section>
			<aside className="recommendations" aria-label="Recommendations">
				<button className="recommendations-toggle" aria-expanded={expanded}
						aria-controls="recommendations-list"
						onClick={() => setRecommendations(expanded ? 'closed' : 'open')}>
					<span aria-hidden="true">{expanded ? '›' : '‹'}</span> Recommendations
				</button>
				<div id="recommendations-list" hidden={!expanded}>
					{recommendations !== 'unopened' && data && <Suggestions groups={data} changed={changed}/>}
				</div>
			</aside>
		</div>
	);
}
