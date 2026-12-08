import {describe, expect, it} from 'vitest';
import type {DownloadSessionItem} from '../../api/types';
import {buildItemTree, itemBadge, type ItemNode, subtreeRecordIds} from './DownloadsPanel';

function item(id: number, parent: number | null, status = 'completed', records: number[] = []): DownloadSessionItem {
	return {
		id,
		parent_id: parent,
		status,
		created_at: 0,
		finished_at: null,
		error_message: null,
		url: `https://example.test/${id}`,
		tags: null,
		generator_invocation: null,
		record_ids: records.map((record_id) => ({record_id, imported_time: null, existing: null})),
	};
}

function shape(nodes: ItemNode[]): unknown[] {
	return nodes.map((node) => (node.children.length ? [node.item.id, shape(node.children)] : node.item.id));
}

describe('download item tree', () => {
	const items = [
		item(1, null),
		item(2, 1),
		item(4, 2, 'failed_error'),
		item(3, 1, 'active'),
		item(5, null),
		item(6, 99),
	];

	it('nests by parent_id with failures leading, then newest roots and discovery order', () => {
		expect(shape(buildItemTree(items))).toEqual([[1, [[2, [4]], 3]], 6, 5]);
	});

	it('lifts failed children and branches containing failures above healthy siblings', () => {
		const tree = buildItemTree([
			item(1, null),
			item(2, 1),
			item(3, 1),
			item(4, 1, 'failed_error'),
			item(5, 3),
			item(6, 5, 'failed_error'),
		]);
		expect(shape(tree)).toEqual([[1, [[3, [[5, [6]]]], 4, 2]]]);
	});

	it('orders each level as errors, running, completed, then incomplete', () => {
		const tree = buildItemTree([
			item(1, null, 'pending'),
			item(2, null),
			item(3, null, 'active'),
			item(4, null, 'failed_error'),
			item(5, null, 'canceled'),
			item(6, null),
			item(7, 6, 'pending'),
			item(8, null),
			item(9, 8, 'active'),
			item(10, null),
			item(11, 10, 'failed_error'),
		]);
		expect(shape(tree)).toEqual([[10, [11]], 4, [8, [9]], 3, 2, [6, [7]], 5, 1]);
	});

	it('counts descendants and their failures and running items', () => {
		const root = buildItemTree(items).find((node) => node.item.id === 1)!;
		expect(root.descendants).toBe(3);
		expect(root.failedBelow).toBe(1);
		expect(root.activeBelow).toBe(1);
	});

	it('keeps matches and the ancestors leading to them', () => {
		const failed = buildItemTree(items, (entry) => entry.status === 'failed_error');
		expect(shape(failed)).toEqual([[1, [[2, [4]]]]]);
	});

	it('counts statuses below even when a filter hides those items', () => {
		const [root] = buildItemTree(items, (entry) => entry.status === 'active');
		expect(root!.failedBelow).toBe(1);
		expect(root!.activeBelow).toBe(1);
	});

	it('shows a completed item as running while anything below is unfinished', () => {
		const [running] = buildItemTree([item(1, null), item(2, 1, 'failed_error'), item(3, 2, 'active')]);
		expect(itemBadge(running!).label).toBe('Running');

		const [waiting] = buildItemTree([item(1, null), item(2, 1, 'pending')]);
		expect(itemBadge(waiting!).label).toBe('Pending');
	});

	it('shows a completed item with failures below as its error count', () => {
		const [one] = buildItemTree([item(1, null), item(2, 1), item(3, 2, 'failed_error')]);
		expect(itemBadge(one!)).toEqual({label: '1 error', tone: 'bad'});

		const [two] = buildItemTree([item(1, null), item(2, 1, 'failed_error'), item(3, 1, 'failed_error')]);
		expect(itemBadge(two!).label).toBe('2 errors');
	});

	it('keeps the status of an item that did not complete', () => {
		const [failed] = buildItemTree([item(1, null, 'failed_error'), item(2, 1, 'active')]);
		expect(itemBadge(failed!).label).toBe('Failed');

		const [done] = buildItemTree([item(1, null), item(2, 1, 'skipped')]);
		expect(itemBadge(done!).label).toBe('Completed');
	});

	it('does not loop on a parent cycle', () => {
		expect(shape(buildItemTree([item(7, 8), item(8, 7)]))).toEqual([[7, [8]]]);
	});

	it('collects records across the whole subtree once', () => {
		const [root] = buildItemTree([item(1, null, 'completed', [10]), item(2, 1, 'completed', [10, 11]), item(3, 2, 'completed', [12])]);
		expect(subtreeRecordIds(root!).toSorted()).toEqual([10, 11, 12]);
	});
});
