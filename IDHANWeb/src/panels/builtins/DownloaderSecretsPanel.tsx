import {type FormEvent, useCallback, useEffect, useState} from 'react';
import {api} from '../../api/client';
import type {DownloaderSecretValue} from '../../api/types';
import type {PanelProps} from '../../host/types';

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
			setError(caught instanceof Error ? caught.message : String(caught));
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

function DownloaderSecretsPanel({host}: PanelProps) {
	const [hostnames, setHostnames] = useState<string[] | null>(null);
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
			setError(caught instanceof Error ? caught.message : String(caught));
		}
	}, []);

	useEffect(() => {
		const controller = new AbortController();
		void refresh(controller.signal);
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
			host.ui.toast(caught instanceof Error ? caught.message : String(caught), {kind: 'error'});
		}
	}

	return (
		<div className="panel-body">
			<p className="metadata">Stored values are never sent back. Replacing a host overwrites all of its
				fields.</p>
			{error && <p className="item-error">{error}</p>}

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
