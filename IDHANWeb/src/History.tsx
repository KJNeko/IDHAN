import {useEffect, useId, useMemo, useRef, useState} from 'react';
import type {ImportHistoryDay} from '@idhan/client';
import {bytes, byteUnits, Status, useArchive, useLoad} from './ui';
import './History.css';

const dayMs = 86400000;
const date = (day: number) => new Date(day * dayMs).toISOString().slice(0, 10);
const dayNumber = (iso: string) => Date.parse(iso) / dayMs;
const sizeColor = '#86bfff';
const averageColor = '#f49fd5';

function averageSize(size: bigint, files: bigint) {
	return files > 0n ? (size + files / 2n) / files : undefined;
}

const lines = [
	{key: 'total', label: 'Current files', color: '#73d6a2', size: false},
	{key: 'removed', label: 'Deleted files', color: '#ff6565', size: false},
	{key: 'ever', label: 'Files ever seen', color: '#c7a5ff', size: false},
	{key: 'size', label: 'Current size', color: sizeColor, size: true},
	{key: 'removedSize', label: 'Deleted size', color: '#ffa347', size: true},
	{key: 'everSize', label: 'Size ever seen', color: '#68dce8', size: true},
] as const;
type Line = (typeof lines)[number];

function timeline(days: ImportHistoryDay[]) {
	// Accumulate the full history before clipping to the selected date range.
	let removed = 0n;
	let importedSize = 0n;
	let removedSize = 0n;

	return days.map((row) => {
		removed += row.deleted;
		importedSize += row.imported_size;
		const size = row.total_size ?? importedSize;
		const dailyDeletedSize = row.deleted_size ?? (importedSize - size - removedSize);
		removedSize += dailyDeletedSize;

		// A deletion can be the first known event for a file with no original import date.
		return {
			...row, time: dayNumber(row.day), size, removed, removedSize, dailyDeletedSize,
			ever: row.total + removed, everSize: size + removedSize,
			average: averageSize(size, row.total),
		};
	});
}

type Point = ReturnType<typeof timeline>[number];

function atDay(points: Point[], time: number): Point {
	const prior = points.findLast((p) => p.time <= time);
	if (prior?.time === time) return prior;
	return {
		day: date(time),
		time,
		average: prior?.average,
		size: prior?.size ?? 0n,
		removedSize: prior?.removedSize ?? 0n,
		everSize: prior?.everSize ?? 0n,
		removed: prior?.removed ?? 0n,
		total: prior?.total ?? 0n,
		ever: prior?.ever ?? 0n,
		imported: 0n,
		deleted: 0n,
		imported_size: 0n,
		dailyDeletedSize: 0n,
	};
}

function tickStep(span: number, count: number) {
	const target = Math.max(1, span / count);
	const unit = 10 ** Math.floor(Math.log10(target));
	return [1, 2, 5, 10].find((n) => n * unit >= target)! * unit;
}

export function History({rev}: { rev: number }) {
	const {client} = useArchive();
	const {data, error} = useLoad(String(rev), () => client.importHistory());
	const hasTotals = data?.days.every((day) => day.total_size !== undefined) ?? false;
	const points = useMemo(() => timeline(data?.days ?? []), [data]);
	if (!points.length) return <Status error={error} loading={!data} empty="No file history."/>;
	return <HistoryCharts points={points} hasTotals={hasTotals}/>;
}

function HistoryCharts({points, hasTotals}: { points: Point[]; hasTotals: boolean }) {
	const [from, setFrom] = useState('');
	const [to, setTo] = useState('');
	const [cursor, inspect] = useState<number>();
	const first = points[0]!;
	const last = points.at(-1)!;
	const start = from ? dayNumber(from) : first.time;
	const end = to ? dayNumber(to) : last.time;
	const range = useMemo(() => {
		if (start > end) return [];
		const slice = points.filter((p) => p.time > start && p.time < end);
		return start === end ? [atDay(points, start)] : [atDay(points, start), ...slice, atDay(points, end)];
	}, [points, start, end]);
	const current = Math.max(start, Math.min(cursor ?? end, end));
	const point = atDay(points, current);
	const previousAverage = atDay(points, current - 1).average;
	const change = point.average !== undefined && previousAverage !== undefined
		? point.average - previousAverage : undefined;
	const shared = {start, end, range, point, hasTotals, inspect, inspecting: cursor !== undefined};

	return (
		<div className="history">
			<div className="row axes">
				<label>
					From{' '}
					<input
						type="date"
						value={from || first.day}
						max={to || last.day}
						onChange={(e) => setFrom(e.target.value)}
					/>
				</label>
				<label>
					To{' '}
					<input
						type="date"
						value={to || last.day}
						min={from || first.day}
						onChange={(e) => setTo(e.target.value)}
					/>
				</label>
				<button
					onClick={() => {
						setFrom('');
						setTo('');
					}}
				>
					Reset dates
				</button>
				<output>
					{point.day} Imported {point.imported.toLocaleString()} ({bytes(point.imported_size)}
					{point.imported > 0n && `, average ${bytes(averageSize(point.imported_size, point.imported))}`})
					Daily deletions{' '}
					{point.deleted.toLocaleString()}{hasTotals && ` (${bytes(point.dailyDeletedSize)})`}
				</output>
			</div>
			<Chart {...shared} kind="files"/>
			<Chart {...shared} kind="storage" change={change}/>
		</div>
	);
}

interface ChartProps {
	kind: 'files' | 'storage';
	start: number;
	end: number;
	range: Point[];
	point: Point;
	hasTotals: boolean;
	inspect: (day?: number) => void;
	inspecting: boolean;
	change?: bigint;
}

function Chart({kind, start, end, range, point, hasTotals, inspect, inspecting, change}: ChartProps) {
	const clipId = useId();
	const storage = kind === 'storage';
	const title = storage ? 'Storage size' : 'File counts';
	const current = point.time;
	const available = useMemo(
		() => lines.filter(line => line.size === storage && (!storage || hasTotals || line.key === 'everSize')),
		[storage, hasTotals],
	);
	const [visible, setVisible] = useState({
		total: true, removed: true, ever: true, size: true, removedSize: true, everSize: true,
	});
	const [averageEnabled, setAverageEnabled] = useState(true);
	const showAverage = storage && hasTotals && averageEnabled;
	const [min, setMin] = useState('');
	const [max, setMax] = useState('');
	const svg = useRef<SVGSVGElement>(null);
	const [{width, height}, resize] = useState({width: 800, height: 440});
	useEffect(() => {
		const observer = new ResizeObserver(([entry]) => {
			if (entry) resize({width: entry.contentRect.width, height: entry.contentRect.height});
		});
		observer.observe(svg.current!);
		return () => observer.disconnect();
	}, []);

	const active = useMemo(() => available.filter(line => visible[line.key]), [available, visible]);
	const peak = useMemo(() => {
		let highest = 1;
		for (const line of active) {
			for (const p of range) highest = Math.max(highest, Number(p[line.key]));
		}
		return highest;
	}, [range, active]);
	const axisBottom = height - 31;
	const averageHeight = showAverage ? Math.max(58, Math.floor((height - 50) * 0.26)) : 0;
	const averageTop = axisBottom - averageHeight;
	const bottom = showAverage ? averageTop - 24 : axisBottom;
	const count = Math.max(2, Math.floor((bottom - 14) / 55));
	const unitIndex = storage ? Math.min(byteUnits.length - 1, Math.floor(Math.log2(Math.max(1, peak / count)) / 10)) : 0;
	const unit = 1024 ** unitIndex;
	const autoStep = tickStep(peak / unit, count) * unit;
	const low = storage ? 0 : Number(min);
	const high = !storage && max ? Number(max) : Math.ceil(peak / autoStep) * autoStep;
	const step = storage ? autoStep : tickStep(high - low, count);
	const valid = start <= end && (storage || (low < high && Number.isSafeInteger(low) && Number.isSafeInteger(high) && low >= 0));
	// Use the same plot margins so each date lines up across both charts.
	const left = 104;
	const right = Math.max(left + 1, width - 16);
	const x = (time: number) =>
		start === end ? (left + right) / 2 : left + ((time - start) * (right - left)) / (end - start);
	const y = (n: number) => bottom - ((n - low) * (bottom - 14)) / (high - low);
	const plotY = (line: Line, p: Point) => y(Number(p[line.key]));
	// Fit the average independently so small shifts remain visible beside archive totals.
	const averageScale = useMemo(() => {
		if (!showAverage) return;
		let minValue = Infinity;
		let maxValue = 0;
		for (const p of range) {
			if (p.average === undefined) continue;
			minValue = Math.min(minValue, Number(p.average));
			maxValue = Math.max(maxValue, Number(p.average));
		}
		if (!Number.isFinite(minValue)) return;
		const padding = Math.max(1, (maxValue - minValue) * 0.08);
		const lower = Math.max(0, minValue - padding);
		const upper = maxValue + padding;
		const scale = (value: number) => axisBottom - (value - lower) * averageHeight / (upper - lower);
		const path: string[] = [];
		let drawing = false;
		for (const p of range) {
			if (drawing) path.push('H' + x(p.time));
			if (p.average !== undefined) {
				const command = drawing ? 'V' : 'M' + x(p.time) + ' ';
				path.push(command + scale(Number(p.average)));
			}
			drawing = p.average !== undefined;
		}
		const labels = minValue === maxValue ? [minValue] : [minValue, maxValue];
		const exact = bytes(BigInt(minValue)) === bytes(BigInt(maxValue)) && minValue !== maxValue;
		const ticks = labels.map(value => ({
			pos: scale(value),
			label: exact ? value.toLocaleString() + ' B' : bytes(BigInt(value)),
		}));
		return {scale, path: path.join(''), ticks};
	}, [showAverage, range, left, right, axisBottom, averageHeight]);
	const intervals = Math.max(0, Math.min(end - start, Math.max(1, Math.floor((right - left) / 115))));
	const ticks = Array.from(
		{length: intervals + 1},
		(_, i) => start + Math.round(((end - start) * i) / (intervals || 1)),
	);
	const levels: number[] = [];
	if (valid) {
		levels.push(low);
		for (let n = Math.ceil(low / step) * step; n < high; n += step) {
			if (y(low) - y(n) > 18 && y(n) - y(high) > 18) levels.push(n);
		}
		levels.push(high);
	}
	const paths = useMemo(
		() =>
			!valid
				? []
				: active.map(line =>
					range
					.map((p, i) => (i === 0 ? 'M' + x(p.time) + ' ' : 'H' + x(p.time) + 'V') + plotY(line, p))
					.join(''),
				),
		[range, active, left, bottom, low, high, valid, right],
	);

	function resetY() {
		setMin('');
		setMax('');
	}

	return (
		<section className="history-chart" aria-label={title}>
			<div className="row legend">
				<h3>{title}</h3>
				{available.map(({key, label, color, size}) => (
					<label key={key} style={{color}}>
						<input
							type="checkbox"
							checked={visible[key]}
							disabled={visible[key] && active.length === 1}
							onChange={() => setVisible({...visible, [key]: !visible[key]})}
						/>
						{label}{' '}
						<b title={size ? point[key].toLocaleString() + ' B' : undefined}>
							{size ? bytes(point[key]) : point[key].toLocaleString()}
						</b>
					</label>
				))}
				{storage && hasTotals && (
					<label style={{color: averageColor}}>
						<input type="checkbox" checked={averageEnabled}
						       onChange={() => setAverageEnabled(!averageEnabled)}/>
						Average file size <b
						title={point.average === undefined ? undefined : point.average.toLocaleString() + ' B'}>
						{bytes(point.average)}
					</b>
					</label>
				)}
				{showAverage && change !== undefined && change !== 0n && (
					<output>Average change {change > 0n ? '+' : ''}{change.toLocaleString()} B</output>
				)}
			</div>
			<svg
				ref={svg}
				tabIndex={0}
				role="img"
				aria-label={title + ' by date'}
				onPointerMove={(e) => {
					const px = e.clientX - e.currentTarget.getBoundingClientRect().left;
					inspect(Math.round(start + ((px - left) * (end - start)) / (right - left)));
				}}
				onPointerLeave={() => inspect(undefined)}
				onKeyDown={(e) => {
					if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') {
						e.preventDefault();
						inspect(Math.max(start, Math.min(end, current + (e.key === 'ArrowLeft' ? -1 : 1))));
					}
				}}
			>
				{valid ? (
					<>
						<defs>
							<clipPath id={clipId}>
								<rect x={left - 3} y={11} width={Math.max(0, right - left + 6)} height={bottom - 8}/>
							</clipPath>
						</defs>
						{levels.map((n) => (
							<g key={n}>
								<line x1={left} x2={right} y1={y(n)} y2={y(n)}/>
								<text x={left - 8} y={y(n) + 4} textAnchor="end">
									{storage ? `${(n / unit).toLocaleString()} ${byteUnits[unitIndex]}` : n.toLocaleString()}
								</text>
							</g>
						))}
						{ticks.map((t, i) => (
							<g key={t}>
								<line x1={x(t)} x2={x(t)} y1={14} y2={axisBottom}/>
								<text
									x={x(t)}
									y={axisBottom + 19}
									textAnchor={!intervals ? 'middle' : i === 0 ? 'start' : i === intervals ? 'end' : 'middle'}
								>
									{date(t)}
								</text>
							</g>
						))}
						{showAverage && (
							<g>
								<line x1={left} x2={right} y1={averageTop} y2={averageTop}/>
								<line x1={left} x2={right} y1={axisBottom} y2={axisBottom}/>
								<text x={left} y={averageTop - 7} style={{fill: averageColor}}>Average file size</text>
								{averageScale ? <>
									<path d={averageScale.path} stroke={averageColor} strokeWidth={2} fill="none"/>
									{point.average !== undefined && (
										<circle cx={x(current)} cy={averageScale.scale(Number(point.average))} r={3}
										        fill={averageColor}/>
									)}
									{averageScale.ticks.map(({pos, label}) => (
										<text key={pos} x={left - 8} textAnchor="end" y={pos + 4}
										      style={{fill: averageColor}}>
											{label}
										</text>
									))}
								</> : <text x={left + 8} y={averageTop + 20}>No stored files in this range</text>}
							</g>
						)}
						{inspecting && (
							<line className="cursor" x1={x(current)} x2={x(current)} y1={14} y2={axisBottom}/>
						)}
						<g clipPath={`url(#${clipId})`}>
							{active.map((line, i) => (
								<g key={line.key}>
									<path d={paths[i]} stroke={line.color} strokeWidth={2} fill="none"
										  strokeDasharray={line.key === 'ever' || line.key === 'everSize' ? '6 4' : undefined}/>
									<circle cx={x(current)} cy={plotY(line, point)} r={3} fill={line.color}/>
								</g>
							))}
						</g>
					</>
				) : (
					<text x="50%" y="50%" textAnchor="middle">
						{start > end ? 'From must precede To.' : 'Invalid file count range.'}
					</text>
				)}
			</svg>
			{!storage && (
				<div className="row axes">
					<label>Min files <input type="number" min="0" value={min} placeholder="0"
											onChange={(e) => setMin(e.target.value)}/></label>
					<label>Max files <input type="number" min="1" value={max} placeholder={String(high)}
											onChange={(e) => setMax(e.target.value)}/></label>
					<button onClick={resetY}>Refit file axis</button>
				</div>
			)}
		</section>
	);
}
