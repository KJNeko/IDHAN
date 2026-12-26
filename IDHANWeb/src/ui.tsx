import {createContext, useContext, useEffect, useMemo, useState, type ReactNode} from 'react';
import type {IDHANClient, TagDomain} from '@idhan/client';

export const pages = ['Library', 'Tags', 'Import', 'History', 'Downloads', 'Subscriptions', 'Jobs', 'Network', 'Activity'] as const;
export type Page = (typeof pages)[number];
export const Archive = createContext<{
	client: IDHANClient;
	domains: TagDomain[];
	open: (id: number) => void;
	subscriptionId?: number;
	openSubscription: (id: number) => void;
	downloadSessionId?: number;
	openDownloads: (id?: number) => void;
	search: (text: string) => void;
	refresh: () => void;
}>(null!);
export const useArchive = () => useContext(Archive);
export const message = (error: unknown) => (error instanceof Error ? error.message : String(error));

export function useLoad<T>(key: string, load: (signal: AbortSignal) => Promise<T>) {
	const [state, set] = useState<{ key: string; data?: T; error?: string }>();
	useEffect(() => {
		const controller = new AbortController();
		const {signal} = controller;
		set({key});
		Promise.resolve()
		.then(() => load(signal))
		.then(
			(data) => {
				if (!signal.aborted) set({key, data});
			},
			(e) => {
				if (!signal.aborted) set({key, error: message(e)});
			},
		);
		return () => controller.abort();
	}, [key]);
	return useMemo(() => {
		const current = state?.key === key ? state : undefined;

		function update(change: (data: T) => T) {
			set(previous => previous?.key === key && previous.data !== undefined
				? {...previous, data: change(previous.data)} : previous);
		}

		return {data: current?.data, error: current?.error, update};
	}, [key, state]);
}

export function Status({error, loading, empty}: { error?: string; loading?: boolean; empty?: ReactNode }) {
	return error ? (
		<p role="alert">{error}</p>
	) : loading ? (
		<p role="status">Loading…</p>
	) : empty ? (
		<section className="empty">{empty}</section>
	) : null;
}

export function Action({
						   run,
						   children,
						   className,
						   label,
					   }: {
	run: () => Promise<unknown>;
	children: ReactNode;
	className?: string;
	label?: string;
}) {
	const [status, set] = useState('');
	return (
		<span>
			<button
				className={className}
				aria-label={label}
				disabled={status === '…'}
				onClick={async () => {
					set('…');
					try {
						await run();
						set('');
					} catch (e) {
						set(message(e));
					}
				}}
			>
				{children}
				{status === '…' ? '…' : ''}
			</button>
			{status.length > 1 && <small role="alert">{status}</small>}
		</span>
	);
}

export function Domain({value, change, all = false}: { value: string; change: (v: string) => void; all?: boolean }) {
	const {domains} = useArchive();
	return (
		<select aria-label="Tag domain" value={value} onChange={(e) => change(e.target.value)}>
			<option value="">{all ? 'All domains' : 'Choose domain'}</option>
			{domains.map((d) => (
				<option key={d.tag_domain_id} value={d.tag_domain_id}>
					{d.domain_name}
				</option>
			))}
		</select>
	);
}

export const byteUnits = ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB', 'EiB'] as const;

export function bytes(n?: bigint) {
	if (n === undefined) return '—';
	const i = Math.min(byteUnits.length - 1, Math.floor(Math.log2(Math.abs(Number(n)) || 1) / 10));
	return (Number(n) / 1024 ** i).toFixed(i ? 1 : 0) + ' ' + byteUnits[i];
}

export const split = (value: string) =>
	value
	.split(',')
	.map((t) => t.trim())
	.filter(Boolean);

export function TagEditor({ids, done}: { ids: number[]; done: () => void }) {
	const {client} = useArchive();
	const [domain, set] = useState('');
	const [text, edit] = useState('');
	return (
		<div className="row">
			<Domain value={domain} change={set}/>
			<input placeholder="Tags, comma separated" value={text} onChange={(e) => edit(e.target.value)}/>
			{domain && split(text).length > 0 && (
				<Action
					run={async () => {
						await client.addTags(+domain, ids, {tags: split(text)});
						edit('');
						done();
					}}
				>
					Add tags
				</Action>
			)}
		</div>
	);
}
