import type {ReactNode} from 'react';

export function Badge({label, tone}: { label: string; tone: string }) {
	return <span className="badge" data-tone={tone}>{label}</span>;
}

/** One wrapped line of separately spaced facts; empty entries are skipped. */
export function Facts({children}: { children: ReactNode[] }) {
	const present = children.filter((child) => child !== null && child !== undefined && child !== false && child !== '');
	if (present.length === 0) return null;

	return <span className="facts">{present.map((child, index) => <span key={index}>{child}</span>)}</span>;
}

/** Relative time with the full timestamp on hover. */
export function Time({seconds, prefix}: { seconds: number; prefix?: string }) {
	const date = new Date(seconds * 1000);
	const label = formatRelativeTime(seconds, Date.now());
	return <time dateTime={date.toISOString()}
	             title={date.toLocaleString()}>{prefix ? `${prefix} ${label}` : label}</time>;
}

export function errorText(error: unknown): string {
	return error instanceof Error ? error.message : String(error);
}

const RELATIVE_UNITS = [
	[86400 * 365, 'year'],
	[86400 * 30, 'month'],
	[86400 * 7, 'week'],
	[86400, 'day'],
	[3600, 'hour'],
	[60, 'minute'],
] as const;

const relativeFormat = new Intl.RelativeTimeFormat(undefined, {numeric: 'auto'});

export function formatRelativeTime(seconds: number, nowMs: number): string {
	const delta = seconds - nowMs / 1000;
	const distance = Math.abs(delta);
	if (distance < 60) return delta < 0 ? 'just now' : 'in under a minute';

	const [size, unit] = RELATIVE_UNITS.find(([unitSeconds]) => distance >= unitSeconds) ?? RELATIVE_UNITS[RELATIVE_UNITS.length - 1]!;
	return relativeFormat.format(Math.round(delta / size), unit);
}

export function formatInterval(seconds: number): string {
	const units = [
		[86400, 'd'],
		[3600, 'h'],
		[60, 'm'],
	] as const;

	for (const [size, suffix] of units) {
		if (seconds >= size && seconds % size === 0) return `${seconds / size}${suffix}`;
	}
	return `${seconds}s`;
}
