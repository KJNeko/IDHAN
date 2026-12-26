import {useEffect, useLayoutEffect, useMemo, useRef, useState} from 'react';
import type {SearchOptions} from '@idhan/client';
import {GalleryMetadata} from './galleryMetadata';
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
			// Prioritize metadata for rows intersecting the viewport.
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

export function useGallery(options: SearchOptions | undefined, rev: number, list: boolean, tileSize: number) {
	const {client} = useArchive();
	const [attempt, retry] = useState(0);
	const key = JSON.stringify([options, rev, attempt]);
	const search = useLoad(key, (signal) => options ? client.search(options, signal) : Promise.resolve(emptyIds));
	const ids = search.data ?? emptyIds;
	useLayoutEffect(() => window.scrollTo(0, 0), [key]);

	const {container, rowStyle, start, end, visibleStart, visibleEnd, paddingTop, paddingBottom} =
		useVisibleRows(ids.length, list, tileSize);
	const viewport = useRef(emptyIds);
	useLayoutEffect(() => {
		viewport.current = ids.slice(visibleStart, visibleEnd);
	}, [ids, visibleStart, visibleEnd]);

	const cache = useMemo(() => new GalleryMetadata(ids), [ids]);
	const [progress, publish] = useState<{
		cache: GalleryMetadata;
		loaded: number;
		tagCounts: { text: string; count: number }[];
	}>();
	const [error, fail] = useState('');
	const [retryInfo, reload] = useState(0);
	useEffect(() => {
		fail('');
		if (!ids.length) return;

		const controller = new AbortController();
		const {signal} = controller;
		let lastUpdate = -Infinity;
		let tagCounts: { text: string; count: number }[] = [];
		cache.load(client, () => viewport.current, signal, () => {
			// Avoid re-sorting a large sidebar after every batch.
			if (!cache.pending.size || performance.now() - lastUpdate >= 2000) {
				tagCounts = Array.from(cache.counts, ([text, count]) => ({text, count}));
				lastUpdate = performance.now();
			}
			publish({cache, loaded: ids.length - cache.pending.size, tagCounts});
		}).catch((reason) => {
			if (!signal.aborted) fail(message(reason));
		});
		return () => controller.abort();
	}, [client, ids, cache, retryInfo]);

	const current = progress?.cache === cache ? progress : undefined;
	return {
		ids, metadata: cache.records, missing: cache.missing, loaded: current?.loaded ?? 0,
		tagCounts: current?.tagCounts, container, rowStyle, paddingTop, paddingBottom,
		visible: ids.slice(start, end),
		loading: options !== undefined && !search.data,
		error: search.error || error,
		retry: () => search.error ? retry((n) => n + 1) : reload((n) => n + 1),
	};
}
