import {Fragment, useCallback, useEffect, useRef, useState, type ReactNode} from 'react';
import type {
	IDHANClient,
	ScheduledGroup,
	ScheduledSubscription,
	SubscriptionState,
	SubscriptionGroupSettings,
	SubscriptionRecommendation,
	GroupSettingsChange,
} from '@idhan/client';
import {Action, bytes, message, Status, useArchive, useLoad} from './ui';
import {useWatch} from './Live';
import {Media} from './Viewer';
import './Subscriptions.css';

// The server includes settings and run details in the schedule snapshot.
// Older servers can return only the fields guaranteed by schedule().
type Group = ScheduledGroup & Partial<SubscriptionGroupSettings>;
type Job = ScheduledSubscription & Partial<SubscriptionState>;
type Changed = (notice: string, clearSearch?: boolean) => void;

function unresolvedErrors(client: IDHANClient, job: Job) {
	const counts = job.session_id == null ? undefined : client.sessions.sessions[job.session_id]?.counts;
	return counts?.unresolved ?? counts?.failed ?? 0;
}

const previewCount = 6;
const soonSeconds = 60 * 60;
const priority = {running: 0, queued: 1, soon: 2, later: 3, inactive: 4} as const;

function description(parameters: SubscriptionState['parameters']) {
	return Object.entries(parameters)
	.map(([key, value]) => key + ' = ' + value)
	.join(' ');
}

function subscriptionName(job: Job) {
	return String(Object.values(job.parameters ?? {})[0] ?? '').trim() || '#' + job.id;
}

function runOrder(job: Job, now: number) {
	if (job.active) return priority.running;
	if (job.pending) return priority.queued;
	if (!job.enabled || job.dead) return priority.inactive;
	return job.next_run_at <= now + soonSeconds ? priority.soon : priority.later;
}

function compareRuns(a: Job, b: Job, now: number) {
	const order = runOrder(a, now);
	const difference = order - runOrder(b, now);
	if (difference) return difference;
	if (order === priority.inactive) {
		const recent = (b.last_finished_at ?? 0) - (a.last_finished_at ?? 0);
		if (recent) return recent;
	}
	return a.next_run_at - b.next_run_at || a.id - b.id;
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

function useSubscriptionRecords(job: Job, expanded: boolean) {
	const {client} = useArchive();
	const card = useRef<HTMLLIElement>(null);
	const [nearby, setNearby] = useState(false);
	const [records, setRecords] = useState<number[]>();
	const [error, fail] = useState('');
	const {id, session_id, last_finished_at} = job;
	const limit = expanded ? 40 : previewCount;

	// Large groups can have thousands of subscriptions. Only follow cards near the viewport.
	useEffect(() => {
		const observer = new IntersectionObserver(([entry]) => {
			if (entry) setNearby(entry.isIntersecting);
		}, {rootMargin: '300px'});
		observer.observe(card.current!);
		return () => observer.disconnect();
	}, []);

	const live = client.event_stream.auth_info?.authed;
	const empty = session_id == null && job.record_count === 0;
	// Reload in post order when a run finishes, even if it imported older posts last.
	useEffect(() => {
		if (!nearby) return;
		fail('');
		if (empty) {
			setRecords([]);
			return;
		}
		if (session_id != null && live) {
			return client.sessions.followRecords(id, session_id, {
				limit,
				onRecords: setRecords,
				onError: (reason) => fail(message(reason)),
			});
		}

		const controller = new AbortController();
		client.subscriptionApi.records(id, {limit}, controller.signal).then(
			(ids) => {
				if (!controller.signal.aborted) setRecords(ids);
			},
			(reason) => {
				if (!controller.signal.aborted) fail(message(reason));
			},
		);
		return () => controller.abort();
	}, [client, id, session_id, live, nearby, limit, last_finished_at, empty]);

	return {card, records, error};
}

function SubscriptionPreview({name, parameters, info, count, size, records, expanded, toggle, countLabel}: {
	name: string;
	parameters: SubscriptionState['parameters'];
	info: ReactNode;
	count?: number;
	size?: bigint;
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
				<button
					aria-label={[countLabel, count?.toLocaleString(), size == null ? undefined : bytes(size)].filter(Boolean).join(' ')}
					aria-expanded={expanded} onClick={toggle}
					title={size == null ? undefined : `${size.toLocaleString()} bytes across all linked records`}>
					{count?.toLocaleString() ?? 'View'}
					{size != null && <small> ({bytes(size)})</small>}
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
	const {client, openDownloads} = useArchive();
	const sessionId = job.session_id;
	const unresolved = unresolvedErrors(client, job);
	const [visible, show] = useState(false);
	const parameters = job.parameters ?? {};
	const {card, records, error} = useSubscriptionRecords(job, visible);
	return (
		<li ref={card}>
			<SubscriptionPreview
				name={subscriptionName(job)}
				parameters={parameters}
				info={
					<span className="subscription-scan">
						{job.last_imported_count != null && (job.last_imported_count > 0 || !job.last_error) && (
							<small className={job.last_imported_count > 0 ? 'subscription-new' : undefined}
								   title={'New files imported into the archive ' + timestamp(job.last_finished_at)}>
								{job.last_imported_count.toLocaleString()} new in last run
							</small>
						)}
						<small title={'Next check ' + timestamp(job.next_run_at)}>{timing(job, paused, now)}</small>
					</span>
				}
				count={job.record_count}
				size={job.record_size_bytes}
				countLabel={'Records for subscription ' + job.id}
				records={records?.slice(0, previewCount) ?? []}
				expanded={visible}
				toggle={() => show(!visible)}
			/>
			{error && <p role="alert">Subscription previews: {error}</p>}
			{sessionId != null && unresolved > 0 && (
				<button className="subscription-errors" onClick={() => openDownloads(sessionId)}>
					{unresolved.toLocaleString()} unresolved {unresolved === 1 ? 'error' : 'errors'}
				</button>
			)}
			{job.last_error && sessionId == null && <div role="alert">{job.last_error}</div>}
			{visible && (
				<div className="subscription-details">
					{job.last_error && sessionId != null && <small>Last run reported {job.last_error}</small>}
					<div className="row">
						<strong>#{job.id} {description(parameters)}</strong>
						<small>Last run {timestamp(job.last_finished_at)} Next check{' '}
							{paused || job.dead || !job.enabled ? '—' : timestamp(job.next_run_at)}</small>
						{sessionId != null && (
							<button onClick={() => openDownloads(sessionId)}>View downloads #{sessionId}</button>
						)}
						{job.enabled && !paused && !job.active && !job.pending && (
							<Action run={async () => {
								await client.subscriptionApi.run(job.id);
								changed('Run requested for #' + job.id);
							}}>Run now</Action>
						)}
						{!job.active && (
							<Action className="subscription-delete" run={async () => {
								const name = description(parameters) || subscriptionName(job);
								if (!confirm(`Delete subscription #${job.id} (${name}) and its download session?\nImported records will be kept.`)) return;
								await client.subscriptionApi.deleteSubscription(job.id);
								changed('Deleted subscription #' + job.id, true);
							}}>Delete subscription</Action>
						)}
					</div>
					<Status loading={!records && !error} empty={!records?.length && !error && 'No records yet.'}/>
					{records && <Records ids={records}/>}
				</div>
			)}
		</li>
	);
}

const runSettings = [
	['idle_seconds', 'Delay between items', 0, 31536000],
	['max_running', 'Max simultaneous runs', 1, 100],
] as const;
const recheckSettings = [
	['min_interval_seconds', 'Shortest wait', 60, 31536000],
	['max_interval_seconds', 'Longest wait', 60, 31536000],
	['interval_seconds', 'Fallback wait', 60, 31536000],
	['target_files_per_check', 'Target files per check', 1, 2147483647],
] as const;
const inactivitySettings = [
	['death_post_count', 'Minimum posts', 0, 2147483647],
	['death_period_seconds', 'Activity window', 86400, 315360000],
] as const;
const settings = [...runSettings, ...recheckSettings, ...inactivitySettings];
type Setting = typeof settings[number];

const durationUnits = [['d', 86400], ['h', 3600], ['m', 60], ['s', 1]] as const;

function durationLabel(seconds: number) {
	let result = '';
	for (const [unit, scale] of durationUnits) {
		const amount = Math.floor(seconds / scale);
		if (amount) result += amount + unit;
		seconds %= scale;
	}
	return result || '0s';
}

function parseDuration(input: string) {
	const text = input.trim().toLowerCase();
	if (/^\d+$/.test(text)) return Number(text);
	const parts = /^(?:(\d+)d\s*)?(?:(\d+)h\s*)?(?:(\d+)m\s*)?(?:(\d+)s)?$/.exec(text);
	if (!text || !parts) return NaN;
	return durationUnits.reduce((sum, [, scale], i) => sum + Number(parts[i + 1] ?? 0) * scale, 0);
}

function SettingInput({setting, value, update}: { setting: Setting; value: number; update: (n: number) => void }) {
	const [key, label, min, max] = setting;
	const [draft, setDraft] = useState<string>();
	return <label className="subscription-setting">{label}
		{key.endsWith('_seconds') ?
			<input type="text" spellCheck={false} placeholder="1h1m1s"
				   title="Use d, h, m and s in order. A number alone means seconds."
				   value={draft ?? durationLabel(value)} aria-invalid={!Number.isFinite(value)}
				   onChange={event => {
					   const text = event.target.value;
					   setDraft(text);
					   update(parseDuration(text));
				   }}
				   onBlur={() => {
					   if (Number.isSafeInteger(value)) setDraft(undefined);
				   }}/> :
			<input type="number" min={min} max={max} value={Number.isFinite(value) ? value : ''}
				   onChange={event => update(event.target.valueAsNumber)}/>}
	</label>;
}

function CreateGroup({created}: { created: (id: number) => void }) {
	const {client} = useArchive();
	const {data, error} = useLoad('generators', (signal) => client.subscriptionApi.generators(signal));
	const [name, setName] = useState('');
	const [key, setKey] = useState('');
	const [site, setSite] = useState('');
	const generator = data?.find((g) => g.key === key);
	return (
		<div className="subscription-entry">
			<Status error={error} loading={!data} empty={!data?.length && 'No generators available.'}/>
			{data && data.length > 0 && (
				<div className="row">
					<input aria-label="New group name" placeholder="Group name" maxLength={200}
						   value={name} onChange={(e) => setName(e.target.value)}/>
					<select aria-label="Generator" value={key} onChange={(e) => {
						setKey(e.target.value);
						setSite('');
					}}>
						<option value="">Choose generator</option>
						{data.map((g) => <option key={g.key} value={g.key}>{g.key}</option>)}
					</select>
					{generator && generator.sites.length > 1 && (
						<select aria-label="Site" value={site} onChange={(e) => setSite(e.target.value)}>
							<option value="">Choose site</option>
							{generator.sites.map((value) => <option key={value}>{value}</option>)}
						</select>
					)}
					<Action className="primary" run={async () => {
						if (!name.trim()) throw Error('Enter a group name.');
						if (!generator) throw Error('Choose a generator.');
						if (generator.sites.length > 1 && !site) throw Error('Choose a site.');
						const {id} = await client.subscriptionApi.createGroup({
							name: name.trim(),
							parser: generator.parser,
							generator: generator.generator,
							site_id: site || undefined,
						});
						created(id);
					}}>Create group</Action>
				</div>
			)}
		</div>
	);
}

function GroupEditor({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [change, set] = useState<GroupSettingsChange>({});
	const generators = useLoad('generators', (signal) => client.subscriptionApi.generators(signal));
	const sites = generators.data?.find((g) => g.key === group.generator)?.sites ?? [];
	const delay = change.idle_seconds ?? group.idle_seconds;
	const minimumPosts = change.death_post_count ?? group.death_post_count;

	function section(title: string, fields: readonly Setting[], help: string) {
		if (!fields.some(([key]) => group[key] !== undefined)) return null;
		return <fieldset className={fields.length > 2 ? 'wide-settings' : undefined}>
			<legend>{title}</legend>
			<div className="subscription-settings-grid">
				{fields.map(setting => {
					const [key] = setting;
					const value = change[key] ?? group[key];
					return value !== undefined && <SettingInput key={key} setting={setting} value={value}
                                                                update={n => set({...change, [key]: n})}/>;
				})}
			</div>
			<small>{help}</small>
		</fieldset>;
	}

	return (
		<div className="subscription-entry subscription-settings">
			<div className="subscription-identity">
				<label>
					Group name
					<input value={change.name ?? group.name} onChange={(e) => set({...change, name: e.target.value})}/>
				</label>
				<label>
					Site
					<input list="subscription-sites" placeholder="Automatic for a single site"
						   value={change.site_id ?? group.site_id ?? ''}
						   onChange={(e) => set({...change, site_id: e.target.value})}/>
					<datalist id="subscription-sites">
						{sites.map((site) => <option key={site} value={site}/>)}
					</datalist>
				</label>
			</div>
			<div className="subscription-settings-sections">
				{section('Between items in this group', runSettings, (delay ?? 0) > 0
					? 'The delay starts when an item finishes. Set it to 0s to allow parallel checks. Manual checks skip the delay.'
					: 'With zero wait, items can run together up to the simultaneous run limit.')}
				{section('Rechecking the same item', recheckSettings,
					'The posting rate and file target set the wait within these limits. The fallback applies after errors or when the rate is unknown.')}
				{section('Inactivity', inactivitySettings, minimumPosts === 0
					? 'Inactivity detection is off. Set a minimum above zero to enable it.'
					: 'Items below this posting rate become inactive. Set minimum posts to 0 to disable this rule.')}
			</div>
			<div className="subscription-settings-actions">
				<Action
					className="primary"
					run={async () => {
						if (change.name !== undefined && !change.name.trim()) throw Error('Enter a group name.');
						for (const [key, label, min, max] of settings) {
							const n = change[key];
							if (n === undefined) continue;
							if (key.endsWith('_seconds') && !Number.isFinite(n))
								throw Error('Enter ' + label.toLowerCase() + ' as a duration such as 1h30m or 1h1m1s.');
							if (!Number.isInteger(n) || n < min || n > max) {
								if (key.endsWith('_seconds'))
									throw Error(label + ' must be between ' + durationLabel(min) + ' and ' + durationLabel(max) + '.');
								throw Error(label + ' must be an integer from ' + min + ' to ' + max + '.');
							}
						}
						if (
							(change.min_interval_seconds ?? group.min_interval_seconds ?? 0) >
							(change.max_interval_seconds ?? group.max_interval_seconds ?? Infinity)
						)
							throw Error('Shortest wait cannot exceed longest wait.');
						if (!Object.keys(change).length) throw Error('No settings have changed.');
						await client.subscriptionApi.updateGroup(group.id, change);
						changed('Group settings saved');
					}}
				>
					Save changes
				</Action>
				{group.items.some((job) => job.active) ? (
					<small> Wait for running subscriptions to finish before deleting this group.</small>
				) : (
					<Action className="subscription-delete" run={async () => {
						if (!confirm(`Delete group “${group.name}”, its ${group.items.length} subscriptions and their download sessions? Imported records will be kept.`)) return;
						await client.subscriptionApi.deleteGroup(group.id);
						changed('Deleted group ' + group.name);
					}}>Delete group</Action>
				)}
			</div>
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

	const sorted = jobs.toSorted((a, b) => compareRuns(a, b, now));
	const later = sorted.findIndex(job => runOrder(job, now) === priority.later);
	const inactive = sorted.findIndex(job => runOrder(job, now) === priority.inactive);
	return (
		<ul className="subscription-list">
			{sorted.map((job, index) => (
				<Fragment key={job.id}>
					{index === later && <li className="subscription-divider">Scheduled later</li>}
					{index === inactive && <li className="subscription-divider">
						{paused ? 'Paused' : 'Inactive and disabled'}
                    </li>}
					<Subscription job={job} changed={changed} paused={paused} now={now}/>
				</Fragment>
			))}
		</ul>
	);
}

function GroupChecks({group, changed}: { group: Group; changed: Changed }) {
	const {client} = useArchive();
	const [progress, setProgress] = useState('');
	const stop = useRef(false);
	useEffect(() => () => {
		stop.current = true;
	}, []);
	const idle = group.items.filter((job) => job.enabled && !job.active && !job.pending);

	async function queue(jobs: ScheduledSubscription[], inactive: boolean) {
		const kind = inactive ? 'inactive subscriptions' : 'subscriptions';
		if (!confirm(`Queue checks for ${jobs.length} ${kind} across the entire “${group.name}” group?`)) return;
		stop.current = false;
		let queued = 0;
		try {
			for (const job of jobs) {
				if (stop.current) break;
				setProgress(`Queuing ${queued + 1} of ${jobs.length}`);
				await client.subscriptionApi.run(job.id);
				queued++;
			}
			changed(`Queued ${queued} of ${jobs.length} checks in ${group.name}`);
		} catch (error) {
			changed(`Queued ${queued} of ${jobs.length} checks in ${group.name}. ${message(error)}`);
		} finally {
			setProgress('');
		}
	}

	if (progress) return (
		<>
			<small role="status">{progress}</small>
			<button onClick={() => {
				stop.current = true;
			}}>Stop queuing
			</button>
		</>
	);
	const regular = idle.filter((job) => !job.dead);
	const inactive = idle.filter((job) => job.dead);
	return (
		<>
			{regular.length > 0 && <button onClick={() => queue(regular, false)}>Check group</button>}
			{inactive.length > 0 &&
                <button onClick={() => queue(inactive, true)}>Retry inactive ({inactive.length})</button>}
		</>
	);
}

function ScheduleGroup({group, changed, term, filter}: {
	group: Group;
	changed: Changed;
	term: string;
	filter: (value: string) => void;
}) {
	const {client} = useArchive();
	const {subscriptions} = client;
	const watchError = useWatch(subscriptions, useCallback(
		(enabled) => subscriptions.watchGroup(group.id, enabled), [subscriptions, group.id],
	));
	const live = subscriptions.groups[group.id]?.subscriptions;
	const current = live ? {...group, items: group.items.map(job => live[job.id] ?? job)} : group;
	const [errorsOnly, setErrorsOnly] = useState(false);
	const [panel, toggle] = useState('');
	const [expanded, expand] = useState(true);
	const query = term.trim().toLowerCase();
	const jobs = current.items.filter((job: Job) => {
		if (errorsOnly && !unresolvedErrors(client, job)) return false;
		return !query || subscriptionName(job).toLowerCase().includes(query) ||
			Object.values(job.parameters ?? {}).some((value) => String(value).toLowerCase().includes(query));
	});
	return (
		<section>
			{watchError && <p role="alert">Live updates unavailable: {watchError}</p>}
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
				{expanded && (
					<label>
						<input type="checkbox" checked={errorsOnly} onChange={e => setErrorsOnly(e.target.checked)}/>
						Unresolved errors only
					</label>
				)}
				{group.enabled && <GroupChecks group={current} changed={changed}/>}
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
			{panel === 'Settings' && <GroupEditor group={current} changed={changed}/>}
			{panel === 'Add subscription' && <AddSubscription group={group} changed={changed}/>}
			{expanded &&
				(jobs.length ? (
					<SubscriptionList jobs={jobs} changed={changed} paused={group.enabled === false}/>
				) : (
					<p>{query || errorsOnly ? 'No matching subscriptions.' : 'No subscriptions.'}</p>
				))}
		</section>
	);
}

function Suggestion({item, groups, subscribe, dismiss}: {
	item: SubscriptionRecommendation;
	groups: Group[];
	subscribe: (groupId: number) => Promise<void>;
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
					<strong>{item.generator} {description(item.parameters)}</strong>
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
								await subscribe(selected);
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

function Suggestions({groups, added}: {
	groups: Group[];
	added: (groupId: number, id: number, parameters: SubscriptionState['parameters']) => void;
}) {
	const {client} = useArchive();
	const {data, error, update} = useLoad('', (s) => client.subscriptionApi.recommendations({}, s));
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
							subscribe={async (groupId) => {
								const {id} = await client.subscriptionApi.createSubscription(groupId, item.parameters);
								update(items => items.filter(other => other.id !== item.id));
								added(groupId, id, item.parameters);
							}}
							dismiss={() => hide((h) => [...h, item.id])}
						/>
					))}
				</ul>
			)}
		</>
	);
}

export function Subscriptions({rev = 0}: { rev?: number }) {
	const {client, subscriptionId} = useArchive();
	const countsError = useWatch(client.sessions, useCallback(
		enabled => client.sessions.watchCounts(enabled), [client],
	));
	// Defer loading until first opened, then keep selections and undo history while collapsed.
	const [recommendations, setRecommendations] = useState<'unopened' | 'open' | 'closed'>('unopened');
	const expanded = recommendations === 'open';
	const [revision, refresh] = useState(0);
	const [notice, announce] = useState('');
	const [selection, select] = useState<{ groupId: number; term: string }>();
	const [creating, setCreating] = useState(false);
	const {data, error, update} = useLoad(rev + '-' + revision, (s) => client.subscriptionApi.schedule(s));
	const linkedGroup = !selection && subscriptionId !== undefined
		? data?.find((g) => g.items.some((job) => job.id === subscriptionId))
		: undefined;
	const linkedJob = linkedGroup?.items.find((job) => job.id === subscriptionId);
	const selected = data?.find((g) => g.id === selection?.groupId) ?? linkedGroup ?? data?.[0];
	const savedTerm = selection && selection.groupId === selected?.id ? selection.term : '';
	const term = linkedJob ? subscriptionName(linkedJob) : savedTerm;
	const activeTab = useRef<HTMLButtonElement>(null);
	useEffect(() => {
		activeTab.current?.scrollIntoView({block: 'nearest', inline: 'nearest'});
	}, [selected?.id]);

	function changed(text: string) {
		announce(text);
		refresh((n) => n + 1);
	}

	function added(groupId: number, id: number, parameters: SubscriptionState['parameters']) {
		// The group's live state takes over once the scheduler publishes this ID.
		const now = Math.floor(Date.now() / 1000);
		update(groups => groups.map((group: Group) => {
			if (group.id !== groupId) return group;
			const job: Job = {
				id, parameters, enabled: group.enabled !== false, dead: false,
				active: false, pending: false, next_run_at: now, record_count: 0, record_size_bytes: 0n,
			};
			return {...group, items: [...group.items, job]};
		}));
		announce('Subscription added');
	}

	return (
		<div className="subscriptions">
			<section className="subscription-schedule" aria-label="Subscriptions">
				{notice && <small role="status">{notice}</small>}
				{countsError && <p role="alert">Download error counts unavailable. {countsError}</p>}
				{data && !selection && subscriptionId !== undefined && !linkedJob &&
                    <p role="status">Subscription #{subscriptionId} is no longer available.</p>}
				<Status error={error} loading={!data} empty={!data?.length && 'No subscription groups.'}/>
				{data && (
					<>
						<div className="subscription-tabs" role="group" aria-label="Subscription groups">
							{data.map((g) => {
								const errors = g.items.reduce((total, job) => total + unresolvedErrors(client, job), 0);
								return (
									<button key={g.id} ref={selected?.id === g.id ? activeTab : undefined}
											aria-pressed={selected?.id === g.id}
											onClick={() => select({groupId: g.id, term: ''})}>
										{g.name} <small>{g.items.length.toLocaleString()}</small>
										{errors > 0 && <span
                                            className="subscription-errors"> · {errors.toLocaleString()} unresolved</span>}
									</button>
								);
							})}
							<button aria-expanded={creating} onClick={() => setCreating(!creating)}>+ New group</button>
						</div>
						{creating && <CreateGroup created={(id) => {
							setCreating(false);
							select({groupId: id, term: ''});
							changed('Group created');
						}}/>}
						{selected && <ScheduleGroup key={selected.id} group={selected} term={term}
                                                    filter={(value) => select({groupId: selected.id, term: value})}
                                                    changed={(text, clearSearch) => {
														select((current) => {
															if (current && current.groupId !== selected.id) return current;
															return {
									                            groupId: selected.id,
									                            term: clearSearch ? '' : current?.term ?? term
								                            };
														});
														changed(text);
													}}/>}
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
					{recommendations !== 'unopened' && data && <Suggestions groups={data} added={added}/>}
				</div>
			</aside>
		</div>
	);
}
