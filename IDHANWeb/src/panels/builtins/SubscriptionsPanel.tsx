import {type FormEvent, useCallback, useEffect, useMemo, useRef, useState} from 'react';
import {api, ApiError, EVENT_STREAMS, watchEvents} from '../../api/client';
import type {
	DownloaderGenerator,
	DownloaderGeneratorParameter,
	DownloadSessionError,
	GeneratorParameters,
	SubscriptionGroup,
	SubscriptionStatus,
} from '../../api/types';
import type {HostApi, PanelProps} from '../../host/types';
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

export function subscriptionState(subscription: SubscriptionStatus): { label: string; tone: string } {
	if (subscription.active) return {
		label: subscription.initial_sync_complete ? 'Checking' : 'Syncing',
		tone: 'active'
	};
	if (subscription.dead) return {label: 'Dead', tone: 'neutral'};
	if (!subscription.enabled) return {label: 'Disabled', tone: 'neutral'};
	if (subscription.run_requested) return {label: 'Queued', tone: 'warn'};
	if (subscription.last_error) return {label: 'Error', tone: 'bad'};
	return {label: 'Scheduled', tone: 'good'};
}

function IntervalInput({seconds, disabled, onChange}: {
	seconds: number;
	disabled?: boolean;
	onChange: (seconds: number) => void;
}) {
	const unit = INTERVAL_UNITS.findLast((entry) => seconds % entry.seconds === 0) ?? INTERVAL_UNITS[0];
	const [amount, setAmount] = useState(String(Math.max(1, Math.round(seconds / unit.seconds))));
	const [unitSeconds, setUnitSeconds] = useState<number>(unit.seconds);

	function update(nextAmount: string, nextUnit: number) {
		setAmount(nextAmount);
		setUnitSeconds(nextUnit);
		const value = Number(nextAmount);
		if (Number.isInteger(value) && value > 0) onChange(value * nextUnit);
	}

	return (
		<span className="field-row">
            <input type="number" min={1} value={amount} disabled={disabled} aria-label="Interval"
				   onChange={(event) => update(event.target.value, unitSeconds)}/>
            <select value={unitSeconds} disabled={disabled} aria-label="Interval unit"
					onChange={(event) => update(amount, Number(event.target.value))}>
                {INTERVAL_UNITS.map((entry) => <option key={entry.seconds}
                                                       value={entry.seconds}>{entry.label}</option>)}
            </select>
        </span>
	);
}

function CreateGroup({generators, onCreated}: { generators: DownloaderGenerator[]; onCreated: () => void }) {
	const [name, setName] = useState('');
	const [generatorKey, setGeneratorKey] = useState('');
	const [site, setSite] = useState('');
	const [intervalSeconds, setIntervalSeconds] = useState(86400);
	const [maxRunning, setMaxRunning] = useState(2);
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);

	const generator = generators.find((entry) => entry.key === generatorKey);

	async function submit(event: FormEvent) {
		event.preventDefault();
		if (!generator) return;

		setBusy(true);
		setError(null);
		try {
			await api.subscriptions.createGroup({
				name: name.trim(),
				parser: generator.parser,
				generator: generator.generator,
				site_id: site || null,
				interval_seconds: intervalSeconds,
				max_running: maxRunning,
				enabled: true,
			});
			setName('');
			onCreated();
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	return (
		<details className="event">
			<summary><strong>New group</strong></summary>
			<form className="form-grid item-history" onSubmit={(event) => void submit(event)}>
				<label>
					<span>Name</span>
					<input value={name} disabled={busy} onChange={(event) => setName(event.target.value)}/>
				</label>
				<label>
					<span>Generator</span>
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
							<option value="">Default</option>
							{generator.sites.map((entry) => <option key={entry} value={entry}>{entry}</option>)}
						</select>
					</label>
				)}
				<label>
					<span>Check every</span>
					<IntervalInput seconds={intervalSeconds} disabled={busy} onChange={setIntervalSeconds}/>
				</label>
				<label>
					<span>Run at once</span>
					<input type="number" min={1} max={100} value={maxRunning} disabled={busy}
						   onChange={(event) => setMaxRunning(Number(event.target.value))}/>
				</label>
				<div className="field-row">
					<button type="submit" disabled={busy || !generator || name.trim().length === 0}>Create group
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
			<p className="metadata">Put several values on separate lines in one field to add a subscription for
				each.</p>
			<GeneratorParameterFields parameters={generator.parameters} values={values} disabled={busy} multiline
									  onChange={setValues}/>
			<div className="field-row">
				<button type="submit" disabled={busy}>
					{lineCount > 1 ? `Add ${lineCount} subscriptions` : 'Add'}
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

function SubscriptionErrors({subscriptionId}: { subscriptionId: number }) {
	const [errors, setErrors] = useState<DownloadSessionError[] | null>(null);
	const [failure, setFailure] = useState<string | null>(null);

	useEffect(() => {
		const controller = new AbortController();
		api.subscriptions.errors(subscriptionId, controller.signal)
		.then(setErrors)
		.catch((caught: unknown) => {
			if (!controller.signal.aborted) setFailure(errorText(caught));
		});
		return () => controller.abort();
	}, [subscriptionId]);

	if (failure) return <p className="item-error">{failure}</p>;
	if (errors === null) return <p className="empty">Loading errors…</p>;
	if (errors.length === 0) return <p className="empty">No failed work in the current session.</p>;

	return (
		<ul className="session-items">
			{errors.map((entry) => (
				<li key={entry.id}>
					<span className="truncate" title={entry.url ?? undefined}>{entry.url ?? `Item #${entry.id}`}</span>
					{entry.error_message && <p className="item-error">{entry.error_message}</p>}
				</li>
			))}
		</ul>
	);
}

function SubscriptionRow({subscription, onChanged, host}: {
	subscription: SubscriptionStatus;
	onChanged: () => void;
	host: HostApi;
}) {
	const [showErrors, setShowErrors] = useState(false);
	const state = subscriptionState(subscription);

	async function act(label: string, action: () => Promise<void>) {
		try {
			await action();
			onChanged();
		} catch (caught) {
			host.ui.toast(`${label} failed: ${errorText(caught)}`, {kind: 'error'});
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

	const scheduled = !subscription.dead && subscription.enabled && !subscription.active;
	const records = subscription.record_ids.length;
	const title = formatParameters(subscription.parameters) || 'No parameters';

	return (
		<li className="process">
			<div className="process-heading">
				<strong className="truncate" title={title}>{title}</strong>
				<Badge label={state.label} tone={state.tone}/>
			</div>
			<Facts>{[
				`#${subscription.id}`,
				scheduled && <Time seconds={subscription.next_run_at} prefix="Next check"/>,
				subscription.last_finished_at !== null &&
                <Time seconds={subscription.last_finished_at} prefix="Last ran"/>,
				!subscription.initial_sync_complete && 'Initial sync pending',
				subscription.session_id !== null && `Session #${subscription.session_id}`,
			]}</Facts>
			{subscription.last_error && <p className="item-error">{subscription.last_error}</p>}
			<div className="field-row">
				<button type="button" disabled={subscription.active}
						onClick={() => void act('Check', () => api.subscriptions.run(subscription.id, false))}>
					Check now
				</button>
				<button type="button" disabled={subscription.active}
						title="Walk the full history instead of stopping at known posts"
						onClick={() => void act('Sync', () => api.subscriptions.run(subscription.id, true))}>
					Full sync
				</button>
				<button type="button"
						onClick={() => void act('Update', () =>
							api.subscriptions.update(subscription.id, {enabled: !subscription.enabled}))}>
					{subscription.enabled ? 'Disable' : 'Enable'}
				</button>
				<button type="button" disabled={records === 0} onClick={showRecords}>
					{records.toLocaleString()} records
				</button>
				<button type="button" aria-pressed={showErrors} onClick={() => setShowErrors((shown) => !shown)}>
					Errors
				</button>
				<button type="button" disabled={subscription.active} onClick={() => {
					if (window.confirm('Delete this subscription? Imported records are kept.')) {
						void act('Delete', () => api.subscriptions.remove(subscription.id));
					}
				}}>
					Delete
				</button>
			</div>
			{showErrors && <SubscriptionErrors subscriptionId={subscription.id}/>}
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
	const [maxRunning, setMaxRunning] = useState(group.max_running);

	const scheduleChanged = intervalSeconds !== group.interval_seconds || maxRunning !== group.max_running;
	const scheduleValid = intervalSeconds >= 60 && Number.isInteger(maxRunning) && maxRunning >= 1 && maxRunning <= 100;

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

	const ordered = group.items.toSorted((left, right) =>
		Number(isFailing(right)) - Number(isFailing(left))
		|| Number(right.active) - Number(left.active)
		|| left.id - right.id);

	return (
		<div className="item-history">
			<div className="field-row">
				<button type="button"
						onClick={() => void update('Update', () =>
							api.subscriptions.updateGroup(group.id, {enabled: !group.enabled}))}>
					{group.enabled ? 'Disable group' : 'Enable group'}
				</button>
				<button type="button" onClick={rename}>Rename</button>
				<button type="button" onClick={remove}>Delete group</button>
			</div>
			<form className="form-grid" onSubmit={(event) => {
				event.preventDefault();
				void update('Update', () =>
					api.subscriptions.updateGroup(group.id, {
						interval_seconds: intervalSeconds,
						max_running: maxRunning
					}));
			}}>
				<label>
					<span>Check every</span>
					<IntervalInput seconds={group.interval_seconds} onChange={setIntervalSeconds}/>
				</label>
				<label>
					<span>Run at once</span>
					<input type="number" min={1} max={100} value={maxRunning}
						   onChange={(event) => setMaxRunning(Number(event.target.value))}/>
				</label>
				<div className="field-row">
					<button type="submit" disabled={!scheduleChanged || !scheduleValid}>Save schedule</button>
				</div>
			</form>

			<AddSubscription group={group} generator={generator} onAdded={onChanged}/>

			<section className="item-attempt">
				<h3>Subscriptions</h3>
				{ordered.length === 0 && <p className="empty">No subscriptions in this group.</p>}
				<ul className="process-list">
					{ordered.map((subscription) => (
						<SubscriptionRow key={subscription.id} subscription={subscription} onChanged={onChanged}
										 host={host}/>
					))}
				</ul>
			</section>
		</div>
	);
}

function SubscriptionsPanel({host}: PanelProps) {
	const [groups, setGroups] = useState<SubscriptionGroup[] | null>(null);
	const [generators, setGenerators] = useState<DownloaderGenerator[]>([]);
	const [openIds, setOpenIds] = useState<ReadonlySet<number>>(new Set());
	const [error, setError] = useState<string | null>(null);
	const pending = useRef<ReturnType<typeof setTimeout> | null>(null);

	const refresh = useCallback(async () => {
		try {
			setGroups(await api.subscriptions.list());
			setError(null);
		} catch (caught) {
			setError(errorText(caught));
		}
	}, []);

	useEffect(() => {
		void refresh();
		const controller = new AbortController();
		api.downloader.generators(controller.signal).then(setGenerators).catch(() => setGenerators([]));
		return () => controller.abort();
	}, [refresh]);

	useEffect(() => {
		const stop = watchEvents({
			onEvent: () => {
				if (pending.current !== null) return;
				pending.current = setTimeout(() => {
					pending.current = null;
					void refresh();
				}, REFRESH_DELAY_MS);
			},
		}, [EVENT_STREAMS.subscription]);
		return () => {
			stop();
			if (pending.current !== null) clearTimeout(pending.current);
		};
	}, [refresh]);

	const orderedGroups = useMemo(() => (groups ?? []).toSorted((left, right) =>
		Number(right.items.some(isFailing)) - Number(left.items.some(isFailing))), [groups]);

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
			<CreateGroup generators={generators} onCreated={() => void refresh()}/>
			{error && <p className="item-error">{error}</p>}
			{groups === null && !error && <p className="empty">Loading subscriptions…</p>}
			{groups?.length === 0 && <p className="empty">No subscription groups.</p>}

			<ul className="process-list">
				{orderedGroups.map((group) => {
					const open = openIds.has(group.id);
					const running = group.items.filter((item) => item.active).length;
					const failing = group.items.filter(isFailing).length;
					const dead = group.items.filter((item) => item.dead).length;
					const generator = generators.find((entry) => entry.key === group.generator);
					const count = group.items.length;

					return (
						<li className="event" key={group.id}>
							<details open={open} onToggle={(event) => toggle(group.id, event.currentTarget.open)}>
								<summary>
                                    <span className="summary-title">
                                        <strong>{group.name}</strong>
										{!group.enabled && <Badge label="Disabled" tone="neutral"/>}
										{running > 0 && <Badge label={`${running} running`} tone="active"/>}
										{failing > 0 && <Badge label={`${failing} failing`} tone="bad"/>}
										{dead > 0 && <Badge label={`${dead} dead`} tone="neutral"/>}
                                    </span>
									<Facts>{[
										`${count.toLocaleString()} ${count === 1 ? 'subscription' : 'subscriptions'}`,
										`Every ${formatInterval(group.interval_seconds)}`,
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
