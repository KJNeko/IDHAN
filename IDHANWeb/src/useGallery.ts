import {useEffect, useLayoutEffect, useMemo, useRef, useState} from 'react';
import type {RecordInfo, SearchOptions} from '@idhan/client';
import {message, useArchive, useLoad} from './ui';

const emptyIds: number[] = [];
const initialRange = {start: 0, end: 0, visibleStart: 0, visibleEnd: 0, paddingTop: 0, paddingBottom: 0};
const overscan = 600;
// Keep very large archives within browser limits on the height of a single element.
const maxHeight = 12_000_000;

// Two 16px text lines with 5px and 3px of padding on each side.
const captionHeight = (16 + 2 * 5) + (16 + 2 * 3);
const detailHeight = 30 + 2 * 2 + 1; // Preview, vertical padding and bottom border.

function useVisibleRows(count: number, list: boolean, tileSize: number) {
	const rowHeight = list ? detailHeight : tileSize + captionHeight;
	const rowGap = list ? 0 : 4;
	const pitch = rowHeight + rowGap;
	const rowStyle = {
		gridAutoRows: rowHeight + 'px',
		rowGap,
		gridTemplateColumns: list ? 'minmax(0, 1fr)' : `repeat(auto-fill, min(${tileSize}px, 100%))`,
	};
	const container = useRef<HTMLDivElement>(null);
	const [range, setRange] = useState(initialRange);
	const anchor = useRef<{columns: number; pitch: number; index: number} | null>(null);
	const scrollTarget = useRef<number | null>(null);

	// Wait for the new spacer heights before scrolling into a larger grid.
	useLayoutEffect(() => {
		if (scrollTarget.current === null) return;
		window.scrollTo(0, scrollTarget.current);
		scrollTarget.current = null;
	}, [range]);

	useLayoutEffect(() => {
		const root = container.current;
		if (!root || !count) {
			anchor.current = null;
			setRange(initialRange);
			return;
		}

		const update = () => {
			const items = root.firstElementChild;
			if (!items) return;
			const columns = list ? 1 : getComputedStyle(items).gridTemplateColumns.split(' ').length;
			const rows = Math.ceil(count / columns);
			const height = Math.min(rows * pitch, maxHeight);
			const viewport = window.innerHeight;
			const travel = Math.max(0, height - viewport);
			const top = root.getBoundingClientRect().top;
			const scale = travel ? (rows * pitch - viewport) / travel : 1;
			let offset = Math.min(travel, Math.max(0, -top));

			// Keep the record near the viewport center in view as the column count changes.
			const previous = anchor.current;
			const resizing = previous && (previous.columns !== columns || previous.pitch !== pitch);
			if (resizing && top < 0) {
				const center = (Math.floor(previous.index / columns) + 0.5) * pitch;
				offset = Math.min(travel, Math.max(0, (center - viewport / 2) / scale));
				scrollTarget.current = window.scrollY + top + offset;
			}
			const shift = Math.round(offset * (scale - 1));
			const centerRow = Math.floor((offset + shift + viewport / 2) / pitch);
			const index = resizing ? previous.index : Math.min(count - 1, centerRow * columns);
			anchor.current = {columns, pitch, index};
			const first = Math.max(0, Math.floor((offset + shift - overscan) / pitch));
			const last = Math.min(rows, Math.ceil((offset + shift + viewport + overscan) / pitch));
			const start = first * columns;
			const end = Math.min(count, last * columns);
			// Overscan reserves DOM rows only. Request metadata for rows intersecting the viewport.
			const visibleStart = Math.floor((offset + shift) / pitch) * columns;
			const visibleHeight = Math.max(0, viewport - Math.max(0, top));
			const visibleEnd = Math.min(count, Math.ceil((offset + shift + visibleHeight) / pitch) * columns);
			const paddingTop = Math.max(0, first * pitch - shift);
			const paddingBottom = Math.max(0, height - paddingTop - (last - first) * pitch);
			setRange((old) => !resizing && old.start === start && old.end === end &&
				old.visibleStart === visibleStart && old.visibleEnd === visibleEnd &&
				old.paddingTop === paddingTop && old.paddingBottom === paddingBottom
				? old : {start, end, visibleStart, visibleEnd, paddingTop, paddingBottom});
		};

		update();
		const observer = new ResizeObserver(update);
		observer.observe(root, {box: 'border-box'});
		window.addEventListener('scroll', update, {passive: true});
		window.addEventListener('resize', update);
		return () => {
			observer.disconnect();
			window.removeEventListener('scroll', update);
			window.removeEventListener('resize', update);
		};
	}, [count, list, pitch]);

	return {container, rowStyle, ...range};
}

export function useGallery(options: SearchOptions, rev: number, list: boolean, tileSize: number) {
	const {client} = useArchive();
	const [attempt, retry] = useState(0);
	const key = JSON.stringify([options, rev, attempt]);
	const search = useLoad(key, (signal) => client.search(options, signal));
	const ids = search.data?.record_ids ?? emptyIds;
	useLayoutEffect(() => window.scrollTo(0, 0), [key]);

	const {container, rowStyle, start, end, visibleStart, visibleEnd, paddingTop, paddingBottom} =
		useVisibleRows(ids.length, list, tileSize);
	const [metadata, setMetadata] = useState(new Map<number, RecordInfo | null>());
	const [error, fail] = useState('');
	const [retryInfo, reload] = useState(0);
	useEffect(() => {
		setMetadata(new Map());
		fail('');
	}, [key]);

	useEffect(() => {
		const pending = ids.slice(visibleStart, visibleEnd).filter((id) => !metadata.has(id));
		if (!pending.length) return;

		const controller = new AbortController();
		const {signal} = controller;
		fail('');
		client.metadata(pending, signal).then((batch) => {
			if (signal.aborted) return;
			setMetadata((old) => {
				const next = new Map(old);
				for (const id of batch.missing) next.set(id, null);
				for (const record of batch.records) next.set(record.id, record);
				return next;
			});
		}, (reason) => {
			if (!signal.aborted) fail(message(reason));
		});
		return () => controller.abort();
	}, [client, ids, visibleStart, visibleEnd, retryInfo]);

	const records = useMemo(() => [...metadata.values()].filter((r) => r !== null), [metadata]);
	return {
		ids, records, metadata, container, rowStyle, paddingTop, paddingBottom,
		visible: ids.slice(start, end),
		loading: !search.data,
		error: search.error || error,
		retry: () => search.error ? retry((n) => n + 1) : reload((n) => n + 1),
	};
}
