import {type FormEvent, useCallback, useEffect, useMemo, useRef, useState} from 'react';
import {api, ApiError, EVENT_STREAMS, watchEvents} from '../../api/client';
import type {
	DownloaderGenerator,
	DownloaderGeneratorParameter,
	GeneratorParameters,
	SubscriptionGroup,
	SubscriptionStatus,
} from '../../api/types';
import type {HostApi, PanelProps} from '../../host/types';
import {PanelShortcut} from '../PanelShortcut';
import {openSubscriptionDownloads} from './DownloadsPanel';
import {Badge, errorText, Facts, formatInterval, Time} from './downloaderUi';
import {
	defaultParameters,
	expandParameterLines,
	formatParameters,
	GeneratorParameterFields,
	generatorLabel,
	type ParameterLines,
	parseParameters,
	type RawParameters,
} from './generatorParameters';

const REFRESH_DELAY_MS = 750;

const INTERVAL_UNITS = [
	{label: 'minutes', seconds: 60},
	{label: 'hours', seconds: 3600},
	{label: 'days', seconds: 86400},
] as const;

/** Dead subscriptions stopped posting; they are counted on their own, not as failures. */
export function isFailing(subscription: SubscriptionStatus): boolean {
	return !subscription.dead && subscription.last_error !== null;
}

function subscriptionOrder(subscription: SubscriptionStatus, groupEnabled: boolean): [priority: number, nextCheck: number] {
	if (subscription.active) return [0, 0];
	if (subscription.dead) return [5, 0];
	if (!groupEnabled || !subscription.enabled) return [4, 0];
	if (isFailing(subscription)) return [1, 0];
	if (subscription.run_requested) return [2, 0];
	return [3, subscription.next_run_at];
}

export function subscriptionState(subscription: SubscriptionStatus, groupEnabled = true): {
	label: string;
	tone: string
} {
	if (subscription.active) return {
		label: subscription.initial_sync_complete ? 'Checking' : 'Syncing',
		tone: 'active'
	};
	if (!groupEnabled) return {label: 'Paused by group', tone: 'neutral'};
	if (!subscription.enabled) return {label: 'Paused', tone: 'neutral'};
	if (subscription.dead) return {label: 'Dead', tone: 'neutral'};
	if (subscription.run_requested) return {label: 'Queued', tone: 'warn'};
	if (subscription.last_error) return {label: 'Last check failed', tone: 'bad'};
	return {label: 'Scheduled', tone: 'good'};
}

function IntervalInput({seconds, disabled, minimum = 1, label = 'Interval', onChange}: {
	seconds: number;
	disabled?: boolean;
	minimum?: number;
	label?: string;
	onChange: (seconds: number) => void;
}) {
	const unit = seconds === 0
		? INTERVAL_UNITS[1]
		: INTERVAL_UNITS.findLast((entry) => seconds % entry.seconds === 0) ?? INTERVAL_UNITS[0];
	const [amount, setAmount] = useState(String(Math.max(minimum, Math.round(seconds / unit.seconds))));
	const [unitSeconds, setUnitSeconds] = useState<number>(unit.seconds);

	function update(nextAmount: string, nextUnit: number) {
		setAmount(nextAmount);
		setUnitSeconds(nextUnit);
		const value = Number(nextAmount);
		if (Number.isInteger(value) && value >= minimum) onChange(value * nextUnit);
	}

	return (
		<span className="field-row">
            <input type="number" min={minimum} value={amount} disabled={disabled} aria-label={label}
				   onChange={(event) => update(event.target.value, unitSeconds)}/>
            <select value={unitSeconds} disabled={disabled} aria-label={`${label} unit`}
					onChange={(event) => update(amount, Number(event.target.value))}>
                {INTERVAL_UNITS.map((entry) => <option key={entry.seconds}
                                                       value={entry.seconds}>{entry.label}</option>)}
            </select>
        </span>
	);
}

function CreateGroup({generators, onCreated}: { generators: DownloaderGenerator[]; onCreated: (id: number) => void }) {
	const [name, setName] = useState('');
	const [generatorKey, setGeneratorKey] = useState('');
	const [site, setSite] = useState('');
	const [intervalSeconds, setIntervalSeconds] = useState(30 * 86400);
	const [targetFiles, setTargetFiles] = useState(4);
	const [maxRunning, setMaxRunning] = useState(2);
	const [idleSeconds, setIdleSeconds] = useState(0);
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);
	const [open, setOpen] = useState(false);

	const generator = generators.find((entry) => entry.key === generatorKey);

	async function submit(event: FormEvent) {
		event.preventDefault();
		if (!generator || (generator.sites.length > 1 && !site)) return;

		setBusy(true);
		setError(null);
		try {
			const {id} = await api.subscriptions.createGroup({
				name: name.trim(),
				parser: generator.parser,
				generator: generator.generator,
				site_id: site || null,
				interval_seconds: intervalSeconds,
				target_files_per_check: targetFiles,
				max_running: maxRunning,
				idle_seconds: idleSeconds,
				enabled: true,
			});
			setName('');
			setOpen(false);
			onCreated(id);
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	return (
		<details className="event" open={open} onToggle={(event) => setOpen(event.currentTarget.open)}>
			<summary><strong>Set up a subscription group</strong></summary>
			<form className="form-grid item-history" onSubmit={(event) => void submit(event)}>
				<p className="metadata subscription-form-note">Subscriptions in a group share a source and check
					schedule.</p>
				<label>
					<span>Name</span>
					<input value={name} disabled={busy} onChange={(event) => setName(event.target.value)}/>
				</label>
				<label>
					<span>Source</span>
					<select value={generatorKey} disabled={busy} onChange={(event) => {
						setGeneratorKey(event.target.value);
						setSite('');
					}}>
						<option value="">Choose…</option>
						{generators.map((entry) => (
							<option key={entry.key} value={entry.key}>{generatorLabel(entry)}</option>
						))}
					</select>
				</label>
				{generator && generator.sites.length > 1 && (
					<label>
						<span>Site</span>
						<select value={site} disabled={busy} onChange={(event) => setSite(event.target.value)}>
							<option value="">Choose a site…</option>
							{generator.sites.map((entry) => <option key={entry} value={entry}>{entry}</option>)}
						</select>
					</label>
				)}
				<label>
					<span>Maximum time between checks</span>
					<IntervalInput seconds={intervalSeconds} label="Maximum time between checks" disabled={busy}
					               onChange={setIntervalSeconds}/>
				</label>
				<label>
					<span>Target files per check</span>
					<input type="number" min={1} max={2147483647} required value={targetFiles} disabled={busy}
						   onChange={(event) => setTargetFiles(Number(event.target.value))}/>
				</label>
				<label>
					<span>Simultaneous checks</span>
					<input type="number" min={1} max={100} value={maxRunning} disabled={busy}
						   onChange={(event) => setMaxRunning(Number(event.target.value))}/>
				</label>
				<label>
					<span>Idle between checks</span>
					<IntervalInput seconds={idleSeconds} minimum={0} label="Idle period" disabled={busy}
								   onChange={setIdleSeconds}/>
				</label>
				<div className="field-row">
					<button type="submit" disabled={busy || !generator || name.trim().length === 0
						|| (generator.sites.length > 1 && !site)}>Create group and continue
					</button>
				</div>
				{error && <p className="item-error">{error}</p>}
			</form>
		</details>
	);
}

export interface LineFailure {
	/** The listed value that failed, or an empty string when the form held a single subscription. */
	value: string;
	message: string;
}

export interface LineResults {
	added: number;
	failures: LineFailure[];
	/** Failed values worth submitting again; values the group already has are left out. */
	retry: string[];
}

/** Adds every row on its own, so one bad or duplicate value does not stop the rest. */
export async function addEachLine(
	parameters: readonly DownloaderGeneratorParameter[],
	lines: ParameterLines,
	add: (values: GeneratorParameters) => Promise<unknown>,
): Promise<LineResults> {
	const results: LineResults = {added: 0, failures: [], retry: []};

	for (const row of lines.rows) {
		const value = lines.listKey ? row[lines.listKey] ?? '' : '';
		try {
			await add(parseParameters(parameters, row));
			results.added += 1;
		} catch (caught) {
			const alreadySubscribed = caught instanceof ApiError && caught.status === 409;
			results.failures.push({value, message: errorText(caught)});
			if (!alreadySubscribed) results.retry.push(value);
		}
	}

	return results;
}

function AddSubscription({group, generator, onAdded}: {
	group: SubscriptionGroup;
	generator: DownloaderGenerator | undefined;
	onAdded: () => void;
}) {
	const [values, setValues] = useState<RawParameters>(() => defaultParameters(generator?.parameters ?? []));
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);
	const [failures, setFailures] = useState<LineFailure[]>([]);

	if (!generator) {
		return <p className="item-error">Generator {group.generator} is not loaded, so subscriptions cannot be
			added.</p>;
	}

	let lineCount = 1;
	try {
		lineCount = expandParameterLines(generator.parameters, values).rows.length;
	} catch {
		// submit() reports the error
	}

	async function submit(event: FormEvent) {
		event.preventDefault();
		if (!generator) return;

		setBusy(true);
		setError(null);
		setFailures([]);

		let lines: ParameterLines;
		try {
			lines = expandParameterLines(generator.parameters, values);
		} catch (caught) {
			setError(errorText(caught));
			setBusy(false);
			return;
		}

		const results = await addEachLine(
			generator.parameters,
			lines,
			(parameters) => api.subscriptions.add(group.id, {parameters, enabled: true}),
		);

		const listKey = lines.listKey;
		if (results.failures.length === 0) setValues(defaultParameters(generator.parameters));
		else if (listKey) setValues({...values, [listKey]: results.retry.join('\n')});

		const isBatch = lines.rows.length > 1;
		if (isBatch && results.failures.length > 0) setError(`Added ${results.added} of ${lines.rows.length}.`);
		setFailures(results.failures);

		if (results.added > 0) onAdded();
		setBusy(false);
	}

	return (
		<form className="item-attempt stack" onSubmit={(event) => void submit(event)}>
			<h3>Add subscription</h3>
			{generator.parameters.some((parameter) => parameter.type !== 'integer') &&
                <p className="metadata">To add multiple subscriptions, enter one value per line in a single field.</p>}
			<GeneratorParameterFields parameters={generator.parameters} values={values} disabled={busy} multiline
									  onChange={setValues}/>
			<div className="field-row">
				<button type="submit" disabled={busy}>
					{lineCount > 1 ? `Add ${lineCount} subscriptions` : 'Add subscription'}
				</button>
			</div>
			{error && <p className="item-error">{error}</p>}
			{failures.map((failure, index) => (
				<p key={index} className="item-error">
					{failure.value ? `${failure.value}: ${failure.message}` : failure.message}
				</p>
			))}
		</form>
	);
}

function SubscriptionRow({subscription, groupEnabled, generator, onChanged, host}: {
	subscription: SubscriptionStatus;
	groupEnabled: boolean;
	generator: DownloaderGenerator | undefined;
	onChanged: () => void;
	host: HostApi;
}) {
	const [busy, setBusy] = useState(false);
	const state = subscriptionState(subscription, groupEnabled);

	async function act(label: string, action: () => Promise<void>) {
		setBusy(true);
		try {
			await action();
			onChanged();
		} catch (caught) {
			host.ui.toast(`${label} failed: ${errorText(caught)}`, {kind: 'error'});
		} finally {
			setBusy(false);
		}
	}

	function showRecords() {
		host.results.set({
			ids: Int32Array.from(subscription.record_ids),
			queryMs: 0,
			query: [`subscription #${subscription.id}`],
		});
		host.selection.set([]);
	}

	const checkable = groupEnabled && subscription.enabled && !subscription.active;
	const canCheck = checkable && !busy;
	const scheduled = checkable && !subscription.dead && !subscription.run_requested;
	const records = subscription.record_ids.length;
	const title = formatParameters(subscription.parameters, generator?.parameters) || 'Default settings';
	const sessionId = subscription.session_id;

	return (
		<li className="process">
			<div className="process-heading">
				<strong className="truncate" title={title}>{title}</strong>
				<Badge label={state.label} tone={state.tone}/>
			</div>
			<Facts>{[
				scheduled && <Time seconds={subscription.next_run_at} prefix="Next check"/>,
				subscription.last_finished_at !== null &&
                <Time seconds={subscription.last_finished_at} prefix="Last checked"/>,
				!subscription.active && !subscription.initial_sync_complete && 'First sync pending',
			]}</Facts>
			{subscription.last_error && <p className="item-error">
				{state.tone === 'bad' ? '' : 'Last check failed. '}{subscription.last_error}
            </p>}
			<div className="field-row">
				<button type="button" disabled={!canCheck || subscription.run_requested}
						onClick={() => void act('Check', () => api.subscriptions.run(subscription.id, false))}>
					{subscription.run_requested ? 'Check queued' : subscription.dead && canCheck ? 'Resume and check' : 'Check now'}
				</button>
				{records > 0 &&
                    <button type="button" onClick={showRecords}>View files ({records.toLocaleString()})</button>}
				{sessionId !== null && <button type="button"
                                               onClick={() => openSubscriptionDownloads(sessionId, Boolean(subscription.last_error))}>
					{subscription.last_error ? 'View failed downloads' : 'View downloads'}
                </button>}
			</div>
			<details>
				<summary>Manage subscription</summary>
				<div className="field-row">
					<button type="button" disabled={!canCheck}
							onClick={() => void act('Sync', () => api.subscriptions.run(subscription.id, true))}>
						Sync full history
					</button>
					{groupEnabled && <button type="button" disabled={busy}
                                             onClick={() => void act('Update', () =>
												 api.subscriptions.update(subscription.id, {enabled: !subscription.enabled}))}>
						{subscription.enabled ? 'Pause checks' : 'Resume checks'}
                    </button>}
					<button type="button" disabled={subscription.active || busy} onClick={() => {
						if (window.confirm('Delete this subscription and its download history? Imported files are kept.')) {
							void act('Delete', () => api.subscriptions.remove(subscription.id));
						}
					}}>
						Delete subscription
					</button>
				</div>
			</details>
		</li>
	);
}

function GroupDetail({group, generator, onChanged, host}: {
	group: SubscriptionGroup;
	generator: DownloaderGenerator | undefined;
	onChanged: () => void;
	host: HostApi;
}) {
	const [intervalSeconds, setIntervalSeconds] = useState(group.interval_seconds);
	const [targetFiles, setTargetFiles] = useState(group.target_files_per_check);
	const [maxRunning, setMaxRunning] = useState(group.max_running);
	const [idleSeconds, setIdleSeconds] = useState(group.idle_seconds);
	const [addOpen, setAddOpen] = useState(group.items.length === 0);

	const scheduleChanged = intervalSeconds !== group.interval_seconds || maxRunning !== group.max_running
		|| targetFiles !== group.target_files_per_check || idleSeconds !== group.idle_seconds;
	const scheduleValid = intervalSeconds >= 60 && Number.isInteger(maxRunning) && maxRunning >= 1 && maxRunning <= 100
		&& Number.isInteger(targetFiles) && targetFiles >= 1 && targetFiles <= 2147483647 && idleSeconds >= 0;

	async function update(label: string, action: () => Promise<void>) {
		try {
			await action();
			onChanged();
		} catch (caught) {
			host.ui.toast(`${label} failed: ${errorText(caught)}`, {kind: 'error'});
		}
	}

	function rename() {
		const name = window.prompt('Group name:', group.name)?.trim();
		if (!name || name === group.name) return;
		void update('Rename', () => api.subscriptions.updateGroup(group.id, {name}));
	}

	function remove() {
		if (!window.confirm(`Delete group "${group.name}" and its ${group.items.length} subscriptions?`)) return;
		void update('Delete', () => api.subscriptions.removeGroup(group.id));
	}

	const ordered = group.items.toSorted((left, right) => {
		const [leftPriority, leftNextCheck] = subscriptionOrder(left, group.enabled);
		const [rightPriority, rightNextCheck] = subscriptionOrder(right, group.enabled);
		return leftPriority - rightPriority || leftNextCheck - rightNextCheck || left.id - right.id;
	});

	return (
		<div className="item-history">
			{!group.enabled && <div className="field-row">
                <span className="metadata">Scheduled checks for this group are paused.</span>
                <button type="button" onClick={() => void update('Resume', () =>
					api.subscriptions.updateGroup(group.id, {enabled: true}))}>Resume group
                </button>
            </div>}
			<details open={addOpen} onToggle={(event) => setAddOpen(event.currentTarget.open)}>
				<summary>{ordered.length === 0 ? 'Add your first subscription' : 'Add a subscription'}</summary>
				<AddSubscription key={generator?.key ?? 'unavailable'} group={group} generator={generator}
								 onAdded={onChanged}/>
			</details>
			<details>
				<summary>Group settings</summary>
				<div className="field-row">
					<button type="button"
							onClick={() => void update('Update', () =>
								api.subscriptions.updateGroup(group.id, {enabled: !group.enabled}))}>
						{group.enabled ? 'Pause group' : 'Resume group'}
					</button>
					<button type="button" onClick={rename}>Rename</button>
					<button type="button" onClick={remove}>Delete group</button>
				</div>
				<form className="form-grid" onSubmit={(event) => {
					event.preventDefault();
					void update('Update', () =>
						api.subscriptions.updateGroup(group.id, {
							interval_seconds: intervalSeconds,
							target_files_per_check: targetFiles,
							max_running: maxRunning,
							idle_seconds: idleSeconds
						}));
				}}>
					<label>
						<span>Maximum time between checks</span>
						<IntervalInput seconds={group.interval_seconds} label="Maximum time between checks"
									   onChange={setIntervalSeconds}/>
					</label>
					<label>
						<span>Target files per check</span>
						<input type="number" min={1} max={2147483647} required value={targetFiles}
							   onChange={(event) => setTargetFiles(Number(event.target.value))}/>
					</label>
					<label>
						<span>Simultaneous checks</span>
						<input type="number" min={1} max={100} value={maxRunning}
							   onChange={(event) => setMaxRunning(Number(event.target.value))}/>
					</label>
					<label>
						<span>Idle between checks</span>
						<IntervalInput seconds={group.idle_seconds} minimum={0} label="Idle period"
									   onChange={setIdleSeconds}/>
					</label>
					{idleSeconds > 0 && <p className="metadata subscription-form-note">The group runs one
                        subscription at a time and waits this long after each one finishes. Checking a
                        subscription by hand skips the wait.</p>}
					<div className="field-row">
						<button type="submit" disabled={!scheduleChanged || !scheduleValid}>Save schedule</button>
					</div>
				</form>
			</details>
			{ordered.length > 0 && <ul className="process-list">
				{ordered.map((subscription) => (
					<SubscriptionRow key={subscription.id} subscription={subscription} groupEnabled={group.enabled}
									 generator={generator} onChanged={onChanged} host={host}/>
				))}
            </ul>}
		</div>
	);
}

function SubscriptionsPanel({host}: PanelProps) {
	const [groups, setGroups] = useState<SubscriptionGroup[] | null>(null);
	const [generators, setGenerators] = useState<DownloaderGenerator[]>([]);
	const [openIds, setOpenIds] = useState<ReadonlySet<number>>(new Set());
	const [newGroupId, setNewGroupId] = useState<number | null>(null);
	const newGroup = useRef<HTMLLIElement>(null);
	const [error, setError] = useState<string | null>(null);
	const refreshTimer = useRef<ReturnType<typeof setTimeout> | null>(null);
	const latest = useRef<AbortController | null>(null);

	const refresh = useCallback(async () => {
		latest.current?.abort();
		const request = new AbortController();
		latest.current = request;
		try {
			const listed = await api.subscriptions.list(request.signal);
			if (request.signal.aborted) return;
			setGroups(listed);
			setError(null);
		} catch (caught) {
			if (!request.signal.aborted) setError(errorText(caught));
		}
	}, []);

	useEffect(() => {
		void refresh();
		const controller = new AbortController();
		api.downloader.generators(controller.signal).then(setGenerators).catch(() => setGenerators([]));
		return () => {
			controller.abort();
			latest.current?.abort();
		};
	}, [refresh]);

	useEffect(() => {
		const stop = watchEvents({
			onOpen: () => void refresh(),
			onEvent: () => {
				if (refreshTimer.current !== null) return;
				refreshTimer.current = setTimeout(() => {
					refreshTimer.current = null;
					void refresh();
				}, REFRESH_DELAY_MS);
			},
		}, [EVENT_STREAMS.subscription]);
		return () => {
			stop();
			if (refreshTimer.current !== null) {
				clearTimeout(refreshTimer.current);
				refreshTimer.current = null;
			}
		};
	}, [refresh]);

	useEffect(() => {
		const now = Date.now();
		let nextCheck = Infinity;
		for (const group of groups ?? []) {
			if (!group.enabled) continue;
			for (const item of group.items) {
				const dueAt = item.next_run_at * 1000;
				if (item.enabled && !item.dead && !item.active && !item.pending && dueAt > now) {
					nextCheck = Math.min(nextCheck, dueAt);
				}
			}
		}
		if (!Number.isFinite(nextCheck)) return;
		// The API reports whole seconds, so refresh after the entire due second.
		const delay = Math.min(nextCheck - now + 1000, 2_147_483_647);
		const timer = setTimeout(() => void refresh(), delay);
		return () => clearTimeout(timer);
	}, [groups, refresh]);

	const orderedGroups = useMemo(() => (groups ?? []).toSorted((left, right) =>
		Number(right.items.some((item) => item.active)) - Number(left.items.some((item) => item.active))
		|| Number(right.items.some(isFailing)) - Number(left.items.some(isFailing))), [groups]);
	const totalPending = (groups ?? []).flatMap((group) => group.items).filter((item) => item.pending).length;

	const newGroupPresent = newGroupId !== null && groups?.some((group) => group.id === newGroupId);
	useEffect(() => {
		if (newGroupPresent) newGroup.current?.scrollIntoView?.({block: 'nearest'});
	}, [newGroupId, newGroupPresent]);

	function toggle(groupId: number, open: boolean) {
		setOpenIds((current) => {
			const next = new Set(current);
			if (open) next.add(groupId);
			else next.delete(groupId);
			return next;
		});
	}

	return (
		<div className="panel-body subscriptions">
			<div className="process-heading">
				<h3>Subscription groups</h3>
				{groups !== null && <Badge label={`${totalPending.toLocaleString()} pending`}
                                           tone={totalPending > 0 ? 'warn' : 'neutral'}/>}
				<PanelShortcut type="recommended-subscriptions">Recommendations</PanelShortcut>
			</div>
			<CreateGroup generators={generators} onCreated={(id) => {
				setNewGroupId(id);
				toggle(id, true);
				void refresh();
			}}/>
			{error && <p className="item-error">{error}</p>}
			{groups === null && !error && <p className="empty">Loading subscriptions…</p>}
			{groups?.length === 0 && <p className="empty">Set up a group to start following a source.</p>}

			<ul className="process-list">
				{orderedGroups.map((group) => {
					const open = openIds.has(group.id);
					const pending = group.items.filter((item) => item.pending).length;
					const running = group.items.filter((item) => item.active).length;
					const failing = group.items.filter(isFailing).length;
					const dead = group.items.filter((item) => item.dead).length;
					const generator = generators.find((entry) => entry.key === group.generator);
					const count = group.items.length;

					return (
						<li className="event" key={group.id} ref={group.id === newGroupId ? newGroup : undefined}>
							<details open={open} onToggle={(event) => toggle(group.id, event.currentTarget.open)}>
								<summary>
                                    <span className="summary-title">
                                        <strong>{group.name}</strong>
										{!group.enabled && <Badge label="Paused" tone="neutral"/>}
										{running > 0 && <Badge label={`${running} running`} tone="active"/>}
										{pending > 0 &&
                                            <Badge label={`${pending.toLocaleString()} pending`} tone="warn"/>}
										{failing > 0 && <Badge label={`${failing} failed last check`} tone="bad"/>}
										{dead > 0 && <Badge label={`${dead} dead`} tone="neutral"/>}
                                    </span>
									<Facts>{[
										`${count.toLocaleString()} ${count === 1 ? 'subscription' : 'subscriptions'}`,
										`Up to ${formatInterval(group.interval_seconds)} between checks`,
										group.idle_seconds > 0 && `Idle ${formatInterval(group.idle_seconds)} between checks`,
										group.idle_until !== null &&
                                        <Time seconds={group.idle_until} prefix="Idle, next start"/>,
										generator ? generatorLabel(generator) : group.generator,
										group.site_id,
									]}</Facts>
								</summary>
								{open && <GroupDetail group={group} generator={generator} host={host}
                                                      onChanged={() => void refresh()}/>}
							</details>
						</li>
					);
				})}
			</ul>
		</div>
	);
}

export const subscriptionsPanel = {
	type: 'subscriptions',
	title: 'Subscriptions',
	description: 'Subscription groups: schedule generators, check now, and review failures.',
	component: SubscriptionsPanel,
	configVersion: 1,
	singleton: true,
} as const;
