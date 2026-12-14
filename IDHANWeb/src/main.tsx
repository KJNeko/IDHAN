import {StrictMode, useCallback, useSyncExternalStore} from 'react';
import {createRoot} from 'react-dom/client';
import {
	IDHANClient,
	type DownloadSessionState,
	type EventStore,
	type SessionItem,
	type SubscriptionGroupState
} from "@idhan/client";

const root = document.getElementById('root');
if (!root) throw new Error('#root missing from index.html');


let testing_key = "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb";
const host = import.meta.env.IDHAN_DEV_TARGET ?? 'http://127.0.0.1:16609';

let client = new IDHANClient({host, api_key: testing_key});

const version = await client.version();
const auth = await client.event_stream.ready;

client.log.subscribe("info");

const {subscriptions, sessions, workers} = client;

function useStore(store: EventStore<any>) {
	const subscribe = useCallback((listener: () => void) => store.onChange(listener), [store]);
	useSyncExternalStore(subscribe, () => store.version);
}

function sorted<T extends { id: number }>(entries: Record<string, T>): T[] {
	return Object.values(entries).sort((a, b) => a.id - b.id);
}

function Raw({value}: { value: unknown }) {
	return <code>{JSON.stringify(value)}</code>;
}

function report(promise: Promise<void>) {
	promise.catch(error => console.error(error));
}

function GroupNode({group}: { group: SubscriptionGroupState }) {
	const id = group.id;
	const watched = subscriptions.isWatchingGroup(id);

	return (
		<li>
			<label>
				<input type="checkbox" checked={watched}
					   onChange={event => report(subscriptions.watchGroup(id, event.target.checked))}/>
				<Raw value={{...group, subscriptions: undefined}}/>
			</label>
			{watched && (
				<ul>
					{sorted(group.subscriptions).map(subscription => <li key={subscription.id}><Raw
						value={subscription}/></li>)}
				</ul>
			)}
		</li>
	);
}

function SubscriptionTree() {
	useStore(subscriptions);

	return (
		<ul>
			<li>
				<label>
					<input type="checkbox" checked={subscriptions.isWatchingGroupList()}
						   onChange={event => report(subscriptions.watchGroupList(event.target.checked))}/>
					Subscription groups
				</label>
				<label>
					<input type="checkbox" checked={subscriptions.isWatchingCounts()}
						   onChange={event => report(subscriptions.watchCounts(event.target.checked))}/>
					Counts only
				</label>
				<ul>
					{sorted(subscriptions.groups).map(group => <GroupNode key={group.id} group={group}/>)}
				</ul>
			</li>
		</ul>
	);
}

function ItemNode({item, children}: { item: SessionItem, children: Map<number | null, SessionItem[]> }) {
	return (
		<li>
			<Raw value={item}/>
			{children.has(item.id) && (
				<ul>
					{children.get(item.id)!.map(child => <ItemNode key={child.id} item={child} children={children}/>)}
				</ul>
			)}
		</li>
	);
}

function ItemTree({items}: { items: Record<string, SessionItem> }) {
	const children = new Map<number | null, SessionItem[]>();
	for (const item of sorted(items)) {
		const has_parent = item.parent_id !== undefined && item.parent_id !== null && items[item.parent_id] !== undefined;
		const parent = has_parent ? item.parent_id! : null;
		const siblings = children.get(parent) ?? [];
		siblings.push(item);
		children.set(parent, siblings);
	}

	return (
		<ul>
			{(children.get(null) ?? []).map(root => <ItemNode key={root.id} item={root} children={children}/>)}
		</ul>
	);
}

function SessionNode({session}: { session: DownloadSessionState }) {
	const id = session.id;

	return (
		<li>
			<label>
				<input type="checkbox" checked={sessions.isWatchingItems(id)}
					   onChange={event => report(sessions.watchItems(id, event.target.checked))}/>
				<Raw value={{...session, items: undefined}}/>
			</label>
			{Object.keys(session.items).length > 0 && <ItemTree items={session.items}/>}
		</li>
	);
}

function SessionTree() {
	useStore(sessions);

	return (
		<ul>
			<li>
				<label>
					<input type="checkbox" checked={sessions.isWatchingList()}
						   onChange={event => report(sessions.watchList(event.target.checked))}/>
					Download sessions
				</label>
				<label>
					<input type="checkbox" checked={sessions.isWatchingCounts()}
						   onChange={event => report(sessions.watchCounts(event.target.checked))}/>
					Counts only
				</label>
				<label>
					<input type="checkbox" checked={sessions.isWatchingItems()}
						   onChange={event => report(sessions.watchItems(undefined, event.target.checked))}/>
					Items of all sessions
				</label>
				<ul>
					{sorted(sessions.sessions).map(session => <SessionNode key={session.id} session={session}/>)}
				</ul>
			</li>
		</ul>
	);
}

function WorkerPanel() {
	useStore(workers);

	return (
		<ul>
			<li>
				<label>
					<input type="checkbox" checked={workers.isWatching()}
						   onChange={event => report(workers.watch(event.target.checked))}/>
					Worker stats
				</label>
				{workers.stats && <pre>{JSON.stringify(workers.stats, null, 2)}</pre>}
			</li>
		</ul>
	);
}

createRoot(root).render(
	<StrictMode>
		Host: {host}
		<br/>
		Version: {JSON.stringify(version)}
		<br/>
		Session: {auth.authed ? auth.session_id : 'invalid auth'}
		<br/>
		<SubscriptionTree/>
		<SessionTree/>
		<WorkerPanel/>
	</StrictMode>,
);
