import {useCallback, useEffect, useRef, useState} from 'react';
import {api, ApiError} from '../../api/client';
import type {DownloaderGenerator, SubscriptionGroup, SubscriptionRecommendation} from '../../api/types';
import type {HostApi, PanelProps} from '../../host/types';
import {Badge, errorText, Facts} from './downloaderUi';
import {formatParameters, generatorLabel} from './generatorParameters';

/** Groups a recommendation can be added to: same generator, and the same site or the generator's only one. */
export function matchingGroups(
	recommendation: SubscriptionRecommendation,
	groups: readonly SubscriptionGroup[],
): SubscriptionGroup[] {
	return groups.filter((group) =>
		group.generator === recommendation.generator
		&& (group.site_id === null || group.site_id === recommendation.site_id));
}

function RecommendationRow({recommendation, groups, generator, onSubscribed, onChanged, host}: {
	recommendation: SubscriptionRecommendation;
	groups: SubscriptionGroup[];
	generator: DownloaderGenerator | undefined;
	onSubscribed: () => void;
	onChanged: () => void;
	host: HostApi;
}) {
	const [chosenGroupId, setChosenGroupId] = useState<number | null>(null);
	const [busy, setBusy] = useState(false);

	async function act(label: string, action: () => Promise<unknown>) {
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

	/** A 409 means the group already has this subscription, which is the outcome asked for. */
	async function subscribe(groupId: number) {
		setBusy(true);
		try {
			await api.subscriptions.add(groupId, {parameters: recommendation.parameters, enabled: true});
		} catch (caught) {
			const alreadySubscribed = caught instanceof ApiError && caught.status === 409;
			if (!alreadySubscribed) {
				host.ui.toast(`Subscribe failed: ${errorText(caught)}`, {kind: 'error'});
				setBusy(false);
				return;
			}
		}
		onSubscribed();
	}

	function showRecords() {
		host.results.set({
			ids: Int32Array.from(recommendation.record_ids),
			queryMs: 0,
			query: [`recommended subscription #${recommendation.id}`],
		});
		host.selection.set([]);
	}

	const parameters = formatParameters(recommendation.parameters);
	const title = recommendation.label ?? parameters;
	const records = recommendation.record_ids.length;
	const group = groups.find((entry) => entry.id === chosenGroupId) ?? groups[0];

	return (
		<li className="process">
			<div className="process-heading">
				<strong className="truncate" title={title}>{title}</strong>
				{recommendation.disabled && <Badge label="Disabled" tone="neutral"/>}
			</div>
			<Facts>{[
				generator ? generatorLabel(generator) : recommendation.generator,
				recommendation.site_id,
				recommendation.label !== null && parameters,
			]}</Facts>
			<div className="field-row">
				<button type="button" onClick={showRecords}>
					{records.toLocaleString()} {records === 1 ? 'record' : 'records'}
				</button>
				{group ? (
					<>
						<select value={group.id} disabled={busy} aria-label="Subscription group"
								onChange={(event) => setChosenGroupId(Number(event.target.value))}>
							{groups.map((entry) => <option key={entry.id} value={entry.id}>{entry.name}</option>)}
						</select>
						<button type="button" disabled={busy} onClick={() => void subscribe(group.id)}>
							Subscribe
						</button>
					</>
				) : (
					<span className="metadata">No group for this generator and site</span>
				)}
				<button type="button" disabled={busy}
						onClick={() => void act('Update', () =>
							api.subscriptions.updateRecommendation(recommendation.id, !recommendation.disabled))}>
					{recommendation.disabled ? 'Enable' : 'Disable'}
				</button>
			</div>
		</li>
	);
}

function RecommendedSubscriptionsPanel({host}: PanelProps) {
	const [recommendations, setRecommendations] = useState<SubscriptionRecommendation[] | null>(null);
	const [groups, setGroups] = useState<SubscriptionGroup[]>([]);
	const [generators, setGenerators] = useState<DownloaderGenerator[]>([]);
	const [showDisabled, setShowDisabled] = useState(false);
	const [error, setError] = useState<string | null>(null);

	const latest = useRef<AbortController | null>(null);

	/** Aborts the previous load, so a slow older response cannot replace a newer list. */
	const loadRecommendations = useCallback(async () => {
		latest.current?.abort();
		const controller = new AbortController();
		latest.current = controller;
		try {
			const listed = await api.subscriptions.recommendations(showDisabled, controller.signal);
			if (controller.signal.aborted) return;

			setRecommendations(listed);
			setError(null);
		} catch (caught) {
			if (!controller.signal.aborted) setError(errorText(caught));
		}
	}, [showDisabled]);

	/** Groups only feed the group picker; adding a subscription does not change them. */
	const loadGroups = useCallback(async (signal?: AbortSignal) => {
		try {
			setGroups(await api.subscriptions.list(signal));
		} catch (caught) {
			if (!signal?.aborted) setError(errorText(caught));
		}
	}, []);

	useEffect(() => {
		void loadRecommendations();
	}, [loadRecommendations]);

	useEffect(() => () => latest.current?.abort(), []);

	useEffect(() => {
		const controller = new AbortController();
		void loadGroups(controller.signal);
		api.downloader.generators(controller.signal).then(setGenerators).catch(() => setGenerators([]));
		return () => controller.abort();
	}, [loadGroups]);

	function subscribed(recommendationId: number) {
		setRecommendations((current) => current?.filter((entry) => entry.id !== recommendationId) ?? null);
		void loadRecommendations();
	}

	return (
		<div className="panel-body subscriptions">
			<div className="field-row">
				<button type="button" onClick={() => {
					void loadGroups();
					void loadRecommendations();
				}}>Refresh
				</button>
				<label>
					<input type="checkbox" checked={showDisabled}
						   onChange={(event) => setShowDisabled(event.target.checked)}/>
					<span>Show disabled</span>
				</label>
			</div>
			{error && <p className="item-error">{error}</p>}
			{recommendations === null && !error && <p className="empty">Loading recommendations…</p>}
			{recommendations?.length === 0 && <p className="empty">No recommended subscriptions.</p>}

			<ul className="process-list">
				{recommendations?.map((recommendation) => (
					<RecommendationRow
						key={recommendation.id}
						recommendation={recommendation}
						groups={matchingGroups(recommendation, groups)}
						generator={generators.find((entry) => entry.key === recommendation.generator)}
						onSubscribed={() => subscribed(recommendation.id)}
						onChanged={() => void loadRecommendations()}
						host={host}/>
				))}
			</ul>
		</div>
	);
}

export const recommendedSubscriptionsPanel = {
	type: 'recommended-subscriptions',
	title: 'Recommended subscriptions',
	description: 'Creators of files downloaded outside a subscription, ranked by how many records recommend them.',
	component: RecommendedSubscriptionsPanel,
	configVersion: 1,
	singleton: true,
} as const;
