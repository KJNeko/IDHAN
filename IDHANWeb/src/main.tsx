import {useEffect, useState} from 'react';
import {createRoot} from 'react-dom/client';
import {IDHANClient, IDHANLibrary} from '@idhan/client';
import {Archive, message, pages, useLoad, type Page} from './ui';
import {Gallery} from './Gallery';
import {Tags} from './Relationships';
import {Viewer} from './Viewer';
import {Tools} from './Tools';
import {useTagMenu} from './useTagMenu';
import {TagColors, TagColorsButton} from './TagColors';
import './style.css';

function App() {
	const [client, connect] = useState<IDHANClient>();
	const [error, setError] = useState('');
	const [busy, setBusy] = useState(false);
	const [show, toggle] = useState(false);
	useEffect(() => () => client?.close(), [client]);
	if (client) return <TagColors><Workspace client={client} exit={() => connect(undefined)}/></TagColors>;
	return (
		<div className="login">
			<form
				onSubmit={async (e) => {
					e.preventDefault();
					const options = {
						host: location.origin,
						api_key: String(new FormData(e.currentTarget).get('key')).trim(),
					};
					setBusy(true);
					setError('');
					try {
						if (!(await new IDHANLibrary(options).verifyAuthentication()).authenticated)
							throw Error('Check your API key and try again.');
						connect(new IDHANClient(options));
					} catch (e) {
						setError(message(e));
					} finally {
						setBusy(false);
					}
				}}
			>
				<h1>IDHAN</h1>
				<div className="credentials">
					<label>Server</label>
					<code>{location.host}</code>
					<label htmlFor="key">API key</label>
					<div className="row">
						<input
							id="key"
							name="key"
							type={show ? 'text' : 'password'}
							placeholder="Optional"
							autoComplete="off"
						/>
						<button type="button" onClick={() => toggle(!show)}>
							{show ? 'Hide' : 'Show'}
						</button>
					</div>
				</div>
				{error && <p role="alert">{error}</p>}
				<footer>
					<button className="primary" disabled={busy}>
						{busy ? 'Connecting…' : 'Connect'}
					</button>
				</footer>
			</form>
		</div>
	);
}

function Workspace({client, exit}: { client: IDHANClient; exit: () => void }) {
	const [page, setPage] = useState<Page>('Library');

	// An explicitly submitted empty string searches the whole library.
	const [query, setQuery] = useState<string>();
	const [rev, reload] = useState(0);
	const tagMenu = useTagMenu(() => reload(r => r + 1));
	const [id, view] = useState<number>();
	const [target, setTarget] = useState<{ id: number; visit: number }>();
	const [ids, sequence] = useState<number[]>([]);
	const domains = useLoad(String(rev), (s) => client.tagDomains(s));
	const version = useLoad('', () => client.version());

	function go(p: Page, targetId?: number) {
		setTarget((previous) => targetId === undefined ? undefined :
			{id: targetId, visit: (previous?.visit ?? 0) + 1});
		view(undefined);
		setPage(p);
		window.scrollTo(0, 0);
	}

	function search(text: string) {
		setQuery(text);
		go('Library');
		reload((r) => r + 1);
	}
	return (
		<Archive.Provider
			value={{
				client,
				domains: domains.data ?? [],
				open: view,
				subscriptionId: page === 'Subscriptions' ? target?.id : undefined,
				openSubscription: (id) => go('Subscriptions', id),
				downloadSessionId: page === 'Downloads' ? target?.id : undefined,
				openDownloads: (id) => go('Downloads', id),
				search,
				refresh: () => reload((r) => r + 1),
			}}
		>
			<header className="menubar">
				<strong>IDHAN</strong>
				<nav aria-label="Workspace">
					{pages.map((p) => (
						<button key={p} aria-current={page === p ? 'page' : undefined} onClick={() => go(p)}>
							{p}
						</button>
					))}
				</nav>
				<TagColorsButton/>
				<button onClick={() => reload((r) => r + 1)}>Refresh</button>
				<button onClick={exit}>Sign out</button>
			</header>
			<main aria-label={page} onContextMenu={tagMenu.onContextMenu}>
				{tagMenu.menu}
				{domains.error && <p role="alert">Tag domains unavailable · {domains.error}</p>}
				{page === 'Library' ? (
					<Gallery query={query} rev={rev} sequence={sequence}/>
				) : page === 'Tags' ? (
					<Tags rev={rev}/>
				) : (
					<Tools key={target?.visit} page={page} rev={rev}/>
				)}
			</main>
			<footer className="statusbar">
				<span>{location.host}</span>
				<span>{version.data?.idhan_server_version.string}</span>
				{import.meta.env.VITE_TEST_MEDIA === 'true' && (
					<span className="test">Test images · Changes affect the server</span>
				)}
				<span>{page}</span>
			</footer>
			{id !== undefined && (
				<Viewer key={id} id={id} ids={page === 'Library' ? ids : []} close={() => view(undefined)}/>
			)}
		</Archive.Provider>
	);
}

createRoot(document.getElementById('root')!).render(<App/>);
