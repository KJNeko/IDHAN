import {type FormEvent, useCallback, useEffect, useState} from 'react';
import {api} from '../../api/client';
import type {DownloaderOAuthAttempt, DownloaderOAuthProvider, DownloaderSecretValue} from '../../api/types';
import type {PanelProps} from '../../host/types';
import {errorText} from './downloaderUi';

export function normalizeSecretDomain(domain: string): string {
	if (domain.length === 0 || [...'/\\?#@'].some((character) => domain.includes(character))) {
		throw new Error('Enter a bare hostname, such as e621.net.');
	}
	if (domain.includes(':') && !domain.endsWith(']')) throw new Error('Hostnames must not include a port.');

	const hostname = new URL(`https://${domain}/`).hostname;
	return hostname.endsWith('.') ? hostname.slice(0, -1) : hostname;
}

interface Field {
	key: string;
	value: string;
}

export function fieldsToSecrets(fields: readonly Field[]): Record<string, DownloaderSecretValue> {
	const named = fields
	.map(({key, value}) => ({key: key.trim(), value}))
	.filter(({key}) => key.length > 0);

	const keys = new Set(named.map(({key}) => key));
	if (keys.size !== named.length) throw new Error('Field names must be unique.');

	return Object.fromEntries(named.map(({key, value}) => [key, value]));
}

function SecretEditor({hostname, onSaved, onCancel}: {
	hostname: string | null;
	onSaved: (hostname: string) => void;
	onCancel?: () => void;
}) {
	const [host, setHost] = useState(hostname ?? '');
	const [fields, setFields] = useState<Field[]>([{key: '', value: ''}]);
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);

	function updateField(index: number, patch: Partial<Field>) {
		setFields((current) => current.map((field, position) => (position === index ? {...field, ...patch} : field)));
	}

	async function submit(event: FormEvent) {
		event.preventDefault();
		setBusy(true);
		setError(null);
		try {
			const domain = normalizeSecretDomain(host.trim());
			const secrets = fieldsToSecrets(fields);
			await api.downloader.setSecrets({[domain]: secrets});
			onSaved(domain);
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	return (
		<form className="secret-editor" onSubmit={(event) => void submit(event)}>
			{hostname === null && (
				<input
					value={host}
					placeholder="Hostname"
					aria-label="Hostname"
					autoComplete="off"
					spellCheck={false}
					disabled={busy}
					onChange={(event) => setHost(event.target.value)}
				/>
			)}
			{fields.map((field, index) => (
				<div className="field-row" key={index}>
					<input
						value={field.key}
						placeholder="Field"
						aria-label={`Field ${index + 1} name`}
						autoComplete="off"
						spellCheck={false}
						disabled={busy}
						onChange={(event) => updateField(index, {key: event.target.value})}
					/>
					<input
						type="password"
						value={field.value}
						placeholder="Value"
						aria-label={`Field ${index + 1} value`}
						autoComplete="new-password"
						disabled={busy}
						onChange={(event) => updateField(index, {value: event.target.value})}
					/>
					<button
						type="button"
						disabled={busy || fields.length === 1}
						onClick={() => setFields((current) => current.filter((_, position) => position !== index))}
					>
						Remove
					</button>
				</div>
			))}
			<div className="field-row">
				<button type="button" disabled={busy}
						onClick={() => setFields((current) => [...current, {key: '', value: ''}])}>
					Add field
				</button>
				<button type="submit" disabled={busy || host.trim().length === 0}>
					{hostname === null ? 'Save' : 'Replace'}
				</button>
				{onCancel && <button type="button" disabled={busy} onClick={onCancel}>Cancel</button>}
			</div>
			{error && <p className="item-error">{error}</p>}
		</form>
	);
}

function OAuthLogin({provider, onSaved}: { provider: DownloaderOAuthProvider; onSaved: (hostname: string) => void }) {
	const [attempt, setAttempt] = useState<DownloaderOAuthAttempt | null>(null);
	const [callback, setCallback] = useState('');
	const [busy, setBusy] = useState(false);
	const [error, setError] = useState<string | null>(null);

	async function begin() {
		setBusy(true);
		setError(null);
		setCallback('');
		setAttempt(null);
		try {
			setAttempt(await api.downloader.startOAuth(provider.parser));
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	async function complete(event: FormEvent) {
		event.preventDefault();
		if (!attempt) return;
		setBusy(true);
		setError(null);
		const callbackUrl = callback.trim();
		setCallback('');
		try {
			const {hostname} = await api.downloader.completeOAuth(attempt.id, callbackUrl);
			setAttempt(null);
			onSaved(hostname);
		} catch (caught) {
			setError(errorText(caught));
		} finally {
			setBusy(false);
		}
	}

	return <div className="stack">
		<div className="field-row">
			<strong>{provider.hostname}</strong>
			<button type="button" disabled={busy} onClick={() => void begin()}>
				{attempt ? 'Restart OAuth sign-in' : 'Start OAuth sign-in'}
			</button>
		</div>
		{provider.setup_instructions && <p className="metadata">{provider.setup_instructions}</p>}
		{attempt && <form className="stack" onSubmit={(event) => void complete(event)}>
            <a href={attempt.authorization_url} target="_blank" rel="noreferrer">Open provider sign-in</a>
            <p className="metadata">In the sign-in tab, open the browser’s Network panel and turn on Preserve log before
                signing in.
                Copy the full callback URL beginning with <code>{attempt.callback_url}</code> and submit it promptly.
            </p>
            <label>
                Callback URL
                <input type="password" value={callback} autoComplete="off" spellCheck={false} disabled={busy}
                       onChange={(event) => setCallback(event.target.value)}/>
            </label>
            <div className="field-row">
                <button type="submit" disabled={busy || !callback.trim()}>Finish OAuth sign-in</button>
            </div>
        </form>}
		{error && <p className="item-error">{error}</p>}
	</div>;
}

function DownloaderSecretsPanel({host}: PanelProps) {
	const [hostnames, setHostnames] = useState<string[] | null>(null);
	const [providers, setProviders] = useState<DownloaderOAuthProvider[]>([]);
	const [editing, setEditing] = useState<string | null>(null);
	const [error, setError] = useState<string | null>(null);
	const [editorKey, setEditorKey] = useState(0);

	const refresh = useCallback(async (signal?: AbortSignal) => {
		try {
			const listed = await api.downloader.secrets(signal);
			setHostnames(listed.hostnames);
			setError(null);
		} catch (caught) {
			if (signal?.aborted) return;
			setError(errorText(caught));
		}
	}, []);

	useEffect(() => {
		const controller = new AbortController();
		void refresh(controller.signal);
		api.downloader.oauthProviders(controller.signal).then(setProviders).catch(() => undefined);
		return () => controller.abort();
	}, [refresh]);

	function saved(hostname: string) {
		host.ui.toast(`Saved secrets for ${hostname}.`, {kind: 'success'});
		setEditing(null);
		setEditorKey((key) => key + 1);
		void refresh();
	}

	async function remove(hostname: string) {
		if (!window.confirm(`Remove the secrets for ${hostname}?`)) return;
		try {
			await api.downloader.setSecrets({[hostname]: null});
			void refresh();
		} catch (caught) {
			host.ui.toast(errorText(caught), {kind: 'error'});
		}
	}

	return (
		<div className="panel-body">
			<p className="metadata">Stored values are never sent back. Replacing a host overwrites all of its
				fields.</p>
			{error && <p className="item-error">{error}</p>}
			{providers.length > 0 && <section className="stack">
                <h3 className="list-heading">OAuth sign-in</h3>
				{providers.map((provider) => <OAuthLogin key={provider.parser} provider={provider} onSaved={saved}/>)}
            </section>}

			<h3 className="list-heading">Configured hosts</h3>
			{hostnames === null && !error && <p className="empty">Loading…</p>}
			{hostnames?.length === 0 && <p className="empty">No downloader secrets are configured.</p>}
			<ul className="process-list">
				{hostnames?.map((hostname) => (
					<li className="process" key={hostname}>
						<div className="process-heading">
							<strong>{hostname}</strong>
							<span className="actions">
                                <button type="button"
                                        onClick={() => setEditing(editing === hostname ? null : hostname)}>
                                    Replace
                                </button>
                                <button type="button" onClick={() => void remove(hostname)}>Remove</button>
                            </span>
						</div>
						{editing === hostname && (
							<SecretEditor hostname={hostname} onSaved={saved} onCancel={() => setEditing(null)}/>
						)}
					</li>
				))}
			</ul>

			<h3 className="list-heading">Add host</h3>
			<SecretEditor key={editorKey} hostname={null} onSaved={saved}/>
		</div>
	);
}

export const downloaderSecretsPanel = {
	type: 'downloader-secrets',
	title: 'Downloader Secrets',
	description: 'Credentials the downloader sends to each host.',
	component: DownloaderSecretsPanel,
	configVersion: 1,
	singleton: true,
} as const;
