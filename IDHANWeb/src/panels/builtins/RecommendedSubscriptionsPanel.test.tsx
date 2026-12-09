import {act} from 'react';
import {createRoot} from 'react-dom/client';
import {afterEach, describe, expect, it, vi} from 'vitest';
import {api, ApiError} from '../../api/client';
import type {SubscriptionGroup, SubscriptionRecommendation} from '../../api/types';
import type {PanelProps} from '../../host/types';
import {matchingGroups, recommendedSubscriptionsPanel} from './RecommendedSubscriptionsPanel';

Object.assign(globalThis, {IS_REACT_ACT_ENVIRONMENT: true});

const recommendation: SubscriptionRecommendation = {
	id: 1, generator: 'gelbooru:search', site_id: 'https://gelbooru.com', parameters: {tags: 'artist'},
	label: null, disabled: false, record_ids: [3, 2],
};

function group(id: number, generator: string, site_id: string | null): SubscriptionGroup {
	return {
		id,
		name: `Group ${id}`,
		generator,
		site_id,
		interval_seconds: 86400,
		target_files_per_check: 4,
		max_running: 2,
		idle_seconds: 0,
		idle_until: null,
		enabled: true,
		items: []
	};
}

describe('recommended subscriptions', () => {
	it('offers groups for the same generator on the same or the default site', () => {
		const groups = [
			group(1, 'gelbooru:search', null),
			group(2, 'gelbooru:search', 'https://gelbooru.com'),
			group(3, 'gelbooru:search', 'https://safebooru.org'),
			group(4, 'e621:search', null),
		];
		expect(matchingGroups(recommendation, groups).map((entry) => entry.id)).toEqual([1, 2]);
	});

	afterEach(() => {
		vi.restoreAllMocks();
	});

	function deferred<T>() {
		let resolve: (value: T) => void = () => {
		};
		const promise = new Promise<T>((done) => {
			resolve = done;
		});
		return {promise, resolve};
	}

	async function renderPanel(toast = vi.fn()) {
		const view = document.createElement('div');
		const root = createRoot(view);
		const Panel = recommendedSubscriptionsPanel.component;
		const host = {ui: {toast}} as unknown as PanelProps['host'];
		await act(() => root.render(<Panel host={host}/>));
		return {view, root};
	}

	function shown(view: HTMLElement): string[] {
		return [...view.querySelectorAll('.process strong')].map((title) => title.textContent ?? '');
	}

	function subscribeButton(view: HTMLElement, title: string): HTMLButtonElement {
		const row = [...view.querySelectorAll('.process')].find((entry) =>
			entry.querySelector('strong')?.textContent === title);
		return [...row!.querySelectorAll('button')].find((button) => button.textContent?.trim() === 'Subscribe')!;
	}

	it('keeps a subscribed recommendation hidden when an older reload finishes last', async () => {
		const first = {...recommendation, id: 1, parameters: {tags: 'first'}};
		const second = {...recommendation, id: 2, parameters: {tags: 'second'}};
		const slow = deferred<SubscriptionRecommendation[]>();
		vi.spyOn(api.subscriptions, 'list').mockResolvedValue([group(1, 'gelbooru:search', null)]);
		vi.spyOn(api.downloader, 'generators').mockResolvedValue([]);
		vi.spyOn(api.subscriptions, 'add').mockResolvedValue({id: 9});
		vi.spyOn(api.subscriptions, 'recommendations')
		.mockResolvedValueOnce([first, second])
		.mockReturnValueOnce(slow.promise)
		.mockResolvedValueOnce([]);

		const {view, root} = await renderPanel();
		try {
			expect(shown(view)).toEqual(['tags=first', 'tags=second']);
			await act(() => subscribeButton(view, 'tags=first').click());
			expect(shown(view)).toEqual(['tags=second']);
			await act(() => subscribeButton(view, 'tags=second').click());
			expect(shown(view)).toEqual([]);
			await act(async () => slow.resolve([second]));
			expect(shown(view)).toEqual([]);
			expect(api.subscriptions.list).toHaveBeenCalledOnce();
		} finally {
			await act(() => root.unmount());
		}
	});

	it('treats a subscription the group already has as subscribed', async () => {
		const toast = vi.fn();
		vi.spyOn(api.subscriptions, 'list').mockResolvedValue([group(1, 'gelbooru:search', null)]);
		vi.spyOn(api.downloader, 'generators').mockResolvedValue([]);
		vi.spyOn(api.subscriptions, 'add').mockRejectedValue(new ApiError(409, 'duplicate', null));
		vi.spyOn(api.subscriptions, 'recommendations')
		.mockResolvedValueOnce([recommendation])
		.mockResolvedValueOnce([]);

		const {view, root} = await renderPanel(toast);
		try {
			await act(() => subscribeButton(view, 'tags=artist').click());
			expect(shown(view)).toEqual([]);
			expect(toast).not.toHaveBeenCalled();
		} finally {
			await act(() => root.unmount());
		}
	});

	it('creates a group for a recommendation and subscribes in that group', async () => {
		vi.spyOn(api.subscriptions, 'list').mockResolvedValue([]);
		vi.spyOn(api.downloader, 'generators').mockResolvedValue([{
			key: recommendation.generator, parser: 'gelbooru', generator: 'search',
			sites: [recommendation.site_id], parameters: [],
		}]);
		const createGroup = vi.spyOn(api.subscriptions, 'createGroup').mockResolvedValue({id: 11});
		const add = vi.spyOn(api.subscriptions, 'add').mockResolvedValue({id: 9});
		vi.spyOn(api.subscriptions, 'recommendations')
		.mockResolvedValueOnce([recommendation])
		.mockResolvedValueOnce([]);

		const {view, root} = await renderPanel();
		try {
			const form = view.querySelector<HTMLFormElement>('.process form')!;
			await act(async () => {
				form.dispatchEvent(new SubmitEvent('submit', {bubbles: true, cancelable: true}));
			});
			expect(createGroup).toHaveBeenCalledWith(expect.objectContaining({
				name: 'gelbooru.com', site_id: recommendation.site_id, interval_seconds: 30 * 86400,
			}));
			expect(add).toHaveBeenCalledWith(11, {parameters: recommendation.parameters, enabled: true});
			expect(shown(view)).toEqual([]);
		} finally {
			await act(() => root.unmount());
		}
	});
});
