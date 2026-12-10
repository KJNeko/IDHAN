import {StrictMode, useSyncExternalStore} from 'react';
import {createRoot} from 'react-dom/client';
import {
	IDHANClient,
	type DownloadSessionSummary,
	type SessionItemState,
	type SubscriptionGroupSummary
} from "@idhan/client";

const root = document.getElementById('root');
if (!root) throw new Error('#root missing from index.html');


let testing_key = "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb";
const host = import.meta.env.IDHAN_DEV_TARGET ?? 'http://127.0.0.1:16609';

let client = new IDHANClient({host, api_key: testing_key});

const version = await client.version();
const auth = await client.event_stream.ready;

client.log.subscribe("info");

const subscriptions = client.subscriptions;

function sorted<T extends { id: number }>(entries: Record<string, T>): T[] {
	return Object.values(entries).sort((a, b) => a.id - b.id);
}

function Raw({value}: { value: unknown }) {
	return <code>{JSON.stringify(value)}</code>;
}

function report(promise: Promise<void>) {
	promise.catch(error => console.error(error));
}

function GroupNode({summary}: { summary: SubscriptionGroupSummary }) {
	const id = summary.id;
	const watched = subscriptions.isWatchingGroup(id);
	const group = subscriptions.group(id);

	return (
		<li>
			<label>
				<input type="checkbox" checked={watched}
					   onChange={event => report(subscriptions.watchGroup(id, event.target.checked))}/>
				<Raw value={summary}/>
			</label>
			{watched && group && (
				<>
					<pre>{JSON.stringify({...group, subscriptions: undefined}, null, 2)}</pre>
					<ul>
						{sorted(group.subscriptions).map(summary => <li key={summary.id}><Raw value={summary}/></li>)}
					</ul>
				</>
			)}
		</li>
	);
}

function SubscriptionTree() {
	useSyncExternalStore(listener => subscriptions.onChange(listener), () => subscriptions.version);

	const watched = subscriptions.isWatchingGroupList();

	return (
		<ul>
			<li>
				<label>
					<input type="checkbox" checked={watched}
						   onChange={event => report(subscriptions.watchGroupList(event.target.checked))}/>
					Subscription groups
				</label>
				{watched && subscriptions.group_list && (
					<ul>
						{sorted(subscriptions.group_list).map(summary => <GroupNode key={summary.id}
						                                                            summary={summary}/>)}
					</ul>
				)}
			</li>
		</ul>
	);
}

const sessions = client.sessions;

function ItemNode({item, children}: { item: SessionItemState, children: Map<number | null, SessionItemState[]> }) {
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

function ItemTree({items}: { items: Record<string, SessionItemState> }) {
	const children = new Map<number | null, SessionItemState[]>();
	for (const item of sorted(items)) {
		const siblings = children.get(item.parent_id) ?? [];
		siblings.push(item);
		children.set(item.parent_id, siblings);
	}

	return (
		<ul>
			{(children.get(null) ?? []).map(root => <ItemNode key={root.id} item={root} children={children}/>)}
		</ul>
	);
}

function SessionNode({summary}: { summary: DownloadSessionSummary }) {
	const id = summary.id;
	const watched = sessions.isWatchingSession(id);
	const session = sessions.session(id);

	return (
		<li>
			<label>
				<input type="checkbox" checked={watched}
					   onChange={event => report(sessions.watchSession(id, event.target.checked))}/>
				<Raw value={summary}/>
			</label>
			{watched && session && (
				<>
					<pre>{JSON.stringify({...session, items: undefined}, null, 2)}</pre>
					<ItemTree items={session.items}/>
				</>
			)}
		</li>
	);
}

function SessionTree() {
	useSyncExternalStore(listener => sessions.onChange(listener), () => sessions.version);

	const watched = sessions.isWatchingList();
	const subscribeAll = () => {
		for (const summary of sorted(sessions.session_list ?? {}))
			if (!sessions.isWatchingSession(summary.id))
				report(sessions.watchSession(summary.id, true));
	};

	return (
		<ul>
			<li>
				<label>
					<input type="checkbox" checked={watched}
						   onChange={event => report(sessions.watchList(event.target.checked))}/>
					Download sessions
				</label>
				{watched && sessions.session_list && <button onClick={subscribeAll}>Subscribe to all</button>}
				{watched && sessions.session_list && (
					<ul>
						{sorted(sessions.session_list).map(summary => <SessionNode key={summary.id}
						                                                           summary={summary}/>)}
					</ul>
				)}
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
	</StrictMode>,
);
