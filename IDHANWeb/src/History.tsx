import {useEffect, useMemo, useRef, useState} from 'react';
import type {ImportHistoryDay} from '@idhan/client';
import {bytes, byteUnits, Status, useArchive, useLoad} from './ui';
import './History.css';

const dayMs = 86400000;
const date = (day: number) => new Date(day * dayMs).toISOString().slice(0, 10);
const dayNumber = (iso: string) => Date.parse(iso) / dayMs;
const sizeColor = '#73d6a2';
const lines = [
	{key: 'total', label: 'All files', color: '#86bfff'},
	{key: 'removed', label: 'Deleted files', color: '#ff907b'},
	{key: 'size', label: 'Total size', color: sizeColor},
] as const;

function timeline(days: ImportHistoryDay[], hasTotals: boolean) {
	// The endpoint returns only days with activity. Accumulate before clipping the range.
	let removed = 0n;
	let importedBytes = 0n;

	return days.map((row) => {
		removed += row.deleted;
		importedBytes += row.imported_size;
		return {...row, removed, size: hasTotals ? row.total_size! : importedBytes, time: dayNumber(row.day)};
	});
}

type Point = ReturnType<typeof timeline>[number];

function atDay(points: Point[], time: number): Point {
	const prior = points.findLast((p) => p.time <= time);
	if (prior?.time === time) return prior;
	return {
		day: date(time),
		time,
		size: prior?.size ?? 0n,
		removed: prior?.removed ?? 0n,
		total: prior?.total ?? 0n,
		imported: 0n,
		deleted: 0n,
		imported_size: 0n,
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
	const points = useMemo(() => timeline(data?.days ?? [], hasTotals), [data, hasTotals]);
	if (!points.length) return <Status error={error} loading={!data} empty="No file history."/>;
	return <Chart points={points} hasTotals={hasTotals}/>;
}

function Chart({points, hasTotals}: { points: Point[]; hasTotals: boolean }) {
	const [visible, setVisible] = useState({total: true, removed: true, size: true});
	const [from, setFrom] = useState('');
	const [to, setTo] = useState('');
	const [min, setMin] = useState('');
	const [max, setMax] = useState('');
	const [cursor, inspect] = useState<number>();
	const svg = useRef<SVGSVGElement>(null);
	const [{width, height}, resize] = useState({width: 800, height: 440});
	useEffect(() => {
		const observer = new ResizeObserver(([entry]) => {
			if (entry) resize({width: entry.contentRect.width, height: entry.contentRect.height});
		});
		observer.observe(svg.current!);
		return () => observer.disconnect();
	}, []);

	const first = points[0]!;
	const last = points.at(-1)!;
	const start = from ? dayNumber(from) : first.time;
	const end = to ? dayNumber(to) : last.time;
	const active = lines.filter((line) => visible[line.key]);
	const range = useMemo(() => {
		if (start > end) return [];
		const slice = points.filter((p) => p.time > start && p.time < end);
		return start === end ? [atDay(points, start)] : [atDay(points, start), ...slice, atDay(points, end)];
	}, [points, start, end]);
	const peak = useMemo(
		() =>
			range.reduce(
				(high, p) => Math.max(high, visible.total ? Number(p.total) : 0, visible.removed ? Number(p.removed) : 0),
				1,
			),
		[range, visible],
	);
	const count = Math.max(2, Math.floor((height - 50) / 55));
	const autoStep = tickStep(peak, count);
	const showCounts = visible.total || visible.removed;
	const low = showCounts ? Number(min) : 0;
	const high = showCounts && max ? Number(max) : Math.ceil(peak / autoStep) * autoStep;
	const step = tickStep(high - low, count);
	const valid = start <= end && low < high && Number.isSafeInteger(low) && Number.isSafeInteger(high) && low >= 0;
	const left = showCounts ? high.toLocaleString().length * 7 + 15 : 14;
	const right = width - (visible.size ? 93 : 14);
	const sizePeak = useMemo(() => range.reduce((n, p) => Math.max(n, Number(p.size)), 1), [range]);
	const unitIndex = Math.floor(Math.log2(Math.max(1, sizePeak / count)) / 10);
	const unit = 1024 ** unitIndex;
	const sizeStep = tickStep(sizePeak / unit, count) * unit;
	const sizeTicks = Math.ceil(sizePeak / sizeStep);
	const sizeHigh = sizeStep * sizeTicks;
	const bottom = height - 31;
	const x = (time: number) =>
		start === end ? (left + right) / 2 : left + ((time - start) * (right - left)) / (end - start);
	const y = (n: number) => bottom - ((n - low) * (bottom - 14)) / (high - low);
	const sizeY = (value: number) => bottom - (value / sizeHigh) * (bottom - 14);
	const plotY = (key: (typeof lines)[number]['key'], p: Point) =>
		key === 'size' ? sizeY(Number(p.size)) : y(Number(p[key]));
	const intervals = Math.max(0, Math.min(end - start, Math.max(1, Math.floor((right - left - 60) / 85))));
	const ticks = Array.from(
		{length: intervals + 1},
		(_, i) => start + Math.round(((end - start) * i) / (intervals || 1)),
	);
	const levels: number[] = [];
	if (valid && showCounts) {
		levels.push(low);
		for (let n = Math.ceil(low / step) * step; n < high; n += step) {
			if (y(low) - y(n) > 18 && y(n) - y(high) > 18) levels.push(n);
		}
		levels.push(high);
	}
	const current = Math.max(start, Math.min(cursor ?? end, end));
	const point = atDay(points, current);
	const paths = useMemo(
		() =>
			!valid
				? []
				: lines.map(({key}) =>
					range
					.map((p, i) => (i === 0 ? 'M' + x(p.time) + ' ' : 'H' + x(p.time) + 'V') + plotY(key, p))
					.join(''),
				),
		[range, left, bottom, low, high, valid, right, sizeHigh],
	);

	function resetY() {
		setMin('');
		setMax('');
	}

	return (
		<div className="history">
			<div className="row legend">
				{lines.map(({key, label, color}) => (
					<label key={key} style={{color}}>
						<input
							type="checkbox"
							checked={visible[key]}
							disabled={visible[key] && active.length === 1}
							onChange={() => setVisible({...visible, [key]: !visible[key]})}
						/>
						{key === 'size' && !hasTotals ? 'Imported bytes' : label}{' '}
						<b title={key === 'size' ? point.size.toLocaleString() + ' B' : undefined}>
							{key === 'size' ? bytes(point.size) : point[key].toLocaleString()}
						</b>
					</label>
				))}
				<output>
					{point.day} · Imported {point.imported.toLocaleString()} ({bytes(point.imported_size)}) · Daily
					deletions{' '}
					{point.deleted.toLocaleString()}
				</output>
			</div>
			<svg
				ref={svg}
				tabIndex={0}
				role="img"
				aria-label="File counts and byte size by date"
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
							<clipPath id="history-plot">
								<rect x={left - 3} y={11} width={Math.max(0, right - left + 6)} height={bottom - 8}/>
							</clipPath>
						</defs>
						{levels.map((n) => (
							<g key={n}>
								<line x1={left} x2={right} y1={y(n)} y2={y(n)}/>
								<text x={left - 8} y={y(n) + 4} textAnchor="end">
									{n.toLocaleString()}
								</text>
							</g>
						))}
						{visible.size && (
							<g className="byte-axis">
								<line x1={right} x2={right} y1={14} y2={bottom} style={{stroke: sizeColor}}/>
								{Array.from({length: sizeTicks + 1}, (_, i) => {
									const value = i * sizeStep;
									const pos = sizeY(value);
									return (
										<g key={i}>
											{!showCounts && <line x1={left} x2={right} y1={pos} y2={pos}/>}
											<line x1={right} x2={right + 5} y1={pos} y2={pos}
											      style={{stroke: sizeColor}}/>
											<text x={right + 9} y={pos + 4} style={{fill: sizeColor}}>
												{(value / unit).toLocaleString()} {byteUnits[unitIndex]}
											</text>
										</g>
									);
								})}
							</g>
						)}
						{ticks.map((t, i) => (
							<g key={t}>
								<line x1={x(t)} x2={x(t)} y1={14} y2={bottom}/>
								<text
									x={x(t)}
									y={bottom + 19}
									textAnchor={!intervals ? 'middle' : i === 0 ? 'start' : i === intervals ? 'end' : 'middle'}
								>
									{date(t)}
								</text>
							</g>
						))}
						<g clipPath="url(#history-plot)">
							{cursor !== undefined && (
								<line className="cursor" x1={x(current)} x2={x(current)} y1={14} y2={bottom}/>
							)}
							{lines.map(
								({key, color}, i) =>
									visible[key] && (
										<g key={key}>
											<path d={paths[i]} stroke={color} strokeWidth={2} fill="none"/>
											<circle cx={x(current)} cy={plotY(key, point)} r={3} fill={color}/>
										</g>
									),
							)}
						</g>
					</>
				) : (
					<text x="50%" y="50%" textAnchor="middle">
						{start > end ? 'From must precede To.' : 'Invalid file count range.'}
					</text>
				)}
			</svg>
			<div className="row axes">
				<label>
					Min files{' '}
					<input
						type="number"
						disabled={!showCounts}
						min="0"
						value={min}
						placeholder="0"
						onChange={(e) => setMin(e.target.value)}
					/>
				</label>
				<label>
					Max files{' '}
					<input
						type="number"
						disabled={!showCounts}
						min="1"
						value={max}
						placeholder={String(high)}
						onChange={(e) => setMax(e.target.value)}
					/>
				</label>
				<button disabled={!showCounts} onClick={resetY}>
					Refit file axis
				</button>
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
					Refit X axis
				</button>
			</div>
		</div>
	);
}
