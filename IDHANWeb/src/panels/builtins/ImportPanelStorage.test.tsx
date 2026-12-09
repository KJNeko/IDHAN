import {act} from 'react';
import {createRoot} from 'react-dom/client';
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest';
import {api, watchEvents} from '../../api/client';
import type {PanelProps} from '../../host/types';
import {useLayoutStore} from '../../layout/store';
import {importPanel} from './ImportPanel';
import {downloadsPanel, openSubscriptionDownloads} from './DownloadsPanel';

vi.mock('../../api/client', async importOriginal => {
	const original = await importOriginal<typeof import('../../api/client')>();
	return {
		...original,
		api: {
			...original.api,
			downloader: {...original.api.downloader, generators: vi.fn()},
			downloadSessions: {
				...original.api.downloadSessions,
				list: vi.fn(), get: vi.fn(), create: vi.fn(), add: vi.fn(), retryFailed: vi.fn(),
			},
		},
		watchEvents: vi.fn(),
	};
});
vi.mock('./recordActions', () => ({
	useRecordMenu: () => ({openRecordMenu: vi.fn(), recordMenu: null}),
}));
Object.assign(globalThis, {IS_REACT_ACT_ENVIRONMENT: true});

let unmount: (() => Promise<void>) | undefined;

beforeEach(() => {
	vi.clearAllMocks();
	const session = {
		id: 1, name: 'Downloads', is_subscription: false, active: false,
		pending: 0, running: 0, completed: 0, failed: 0, canceled: 0,
	};
	vi.mocked(api.downloadSessions.list).mockResolvedValue([session]);
	vi.mocked(api.downloadSessions.get).mockResolvedValue({session, items: []});
	vi.mocked(api.downloadSessions.create).mockResolvedValue({id: 1});
	vi.mocked(api.downloader.generators).mockResolvedValue([]);
	vi.mocked(watchEvents).mockReturnValue(() => {
	});
});

afterEach(async () => {
	await unmount?.();
});

async function mount(fetch: ReturnType<typeof vi.fn>, panel = importPanel.component) {
	const container = document.createElement('div');
	document.body.append(container);
	const root = createRoot(container);
	const host = {
		http: {fetch}, selection: {set: vi.fn()}, results: {set: vi.fn()},
		ui: {toast: vi.fn()}, records: {thumbnailUrl: () => '/thumbnail'},
	} as unknown as PanelProps['host'];
	unmount = async () => {
		await act(() => root.unmount());
		container.remove();
	};
	const Panel = panel;
	await act(() => root.render(<Panel host={host}/>));
	return {container, host};
}

function storageFetch(clusters: () => { readonly: boolean }[], upload = () => new Response(JSON.stringify({
	status: 1,
	record_id: 7
}))) {
	return vi.fn(async (path: string) => {
		if (path === '/clusters/list') return new Response(JSON.stringify(clusters()));
		if (path.startsWith('/file/import')) return upload();
		if (path === '/records/7/info') return new Response('', {status: 404});
		throw new Error(`Unexpected request: ${path}`);
	});
}

async function dropFile(container: HTMLElement) {
	const drop = new Event('drop', {bubbles: true, cancelable: true});
	Object.defineProperty(drop, 'dataTransfer', {value: {files: [new File(['bytes'], 'image.png')]}});
	await act(() => {
		container.querySelector('.import-drop')!.dispatchEvent(drop);
	});
}

describe('import storage availability', () => {
	it.each([{clusters: []}, {clusters: [{readonly: true}]}])('blocks file drops without a writable cluster: %j', async ({clusters}) => {
		const fetch = storageFetch(() => clusters);
		const {container} = await mount(fetch);
		expect(container.querySelector('.import-drop')!.getAttribute('aria-disabled')).toBe('true');
		expect(container.querySelector<HTMLInputElement>('input[type=file]')!.disabled).toBe(true);
		expect(container.textContent).toContain(clusters.length ? 'read-only' : 'No storage clusters');
		await dropFile(container);
		expect(fetch.mock.calls.some(([path]) => path.startsWith('/file/import'))).toBe(false);
	});

	it('allows importing when a writable cluster exists alongside a read-only cluster', async () => {
		const fetch = storageFetch(() => [{readonly: true}, {readonly: false}]);
		const {container, host} = await mount(fetch);
		await dropFile(container);
		expect(fetch.mock.calls.some(([path]) => path.startsWith('/file/import'))).toBe(true);
		expect(host.selection.set).toHaveBeenCalledWith([7]);
		expect(container.textContent).toContain('1 imported');
	});

	it('rechecks storage before uploading and notices a cluster becoming read-only', async () => {
		let readonly = false;
		const fetch = storageFetch(() => [{readonly}]);
		const {container} = await mount(fetch);
		readonly = true;
		await dropFile(container);
		expect(fetch.mock.calls.filter(([path]) => path === '/clusters/list')).toHaveLength(2);
		expect(fetch.mock.calls.some(([path]) => path.startsWith('/file/import'))).toBe(false);
		expect(container.textContent).toContain('read-only');
	});

	it('enables importing after storage is made writable and refreshed', async () => {
		let readonly = true;
		const {container} = await mount(storageFetch(() => [{readonly}]));
		readonly = false;
		await act(() => {
			[...container.querySelectorAll('button')].find(button => button.textContent === 'Refresh storage')!.click();
		});
		expect(container.querySelector<HTMLInputElement>('input[type=file]')!.disabled).toBe(false);
	});

	it('shows storage-check errors and keeps imports disabled', async () => {
		const {container} = await mount(vi.fn(async () => new Response('Database unavailable', {status: 503})));
		expect(container.textContent).toContain('Database unavailable');
		expect(container.querySelector<HTMLInputElement>('input[type=file]')!.disabled).toBe(true);
	});

	it('blocks URL submissions in the download panel', async () => {
		const {container} = await mount(storageFetch(() => [{readonly: true}]), downloadsPanel.component);
		expect(container.querySelector<HTMLTextAreaElement>('textarea')!.disabled).toBe(true);
		expect(buttonNamed(container, 'Download URLs').disabled).toBe(true);
		expect(api.downloadSessions.add).not.toHaveBeenCalled();
	});

	it('rechecks storage before queuing a download URL', async () => {
		let readonly = false;
		const {container} = await mount(storageFetch(() => [{readonly}]), downloadsPanel.component);
		const textarea = container.querySelector('textarea')!;
		const setValue = Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value')!.set!;
		await act(() => {
			setValue.call(textarea, 'https://example.test/image.png');
			textarea.dispatchEvent(new Event('input', {bubbles: true}));
		});
		const submit = buttonNamed(container, 'Download URLs');
		expect(submit.disabled).toBe(false);
		readonly = true;
		await act(() => {
			submit.click();
		});
		expect(api.downloadSessions.add).not.toHaveBeenCalled();
		expect(api.downloadSessions.create).not.toHaveBeenCalled();
		expect(container.textContent).toContain('read-only');
	});

	it('creates a session from pasted URLs and reuses it if the queue request fails', async () => {
		vi.mocked(api.downloadSessions.add).mockRejectedValueOnce(new Error('Try again')).mockResolvedValueOnce(undefined);
		const {container} = await mount(storageFetch(() => [{readonly: false}]), downloadsPanel.component);
		const textarea = container.querySelector('textarea')!;
		const setValue = Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value')!.set!;
		await act(() => {
			setValue.call(textarea, 'https://example.test/image.png');
			textarea.dispatchEvent(new Event('input', {bubbles: true}));
		});
		await act(() => buttonNamed(container, 'Download URLs').click());
		expect(textarea.value).toBe('https://example.test/image.png');
		await act(() => buttonNamed(container, 'Download URLs').click());
		expect(api.downloadSessions.create).toHaveBeenCalledOnce();
		expect(api.downloadSessions.add).toHaveBeenLastCalledWith(1, {urls: ['https://example.test/image.png']});
		expect(textarea.value).toBe('');
	});

	it('opens the linked download session with failed items selected', async () => {
		const store = useLayoutStore.getState();
		const addPanel = vi.fn().mockReturnValue('downloads-panel');
		useLayoutStore.setState({addPanel});
		const session = {
			id: 3, name: 'Creator downloads', is_subscription: true, active: false,
			pending: 0, running: 0, completed: 0, failed: 1, canceled: 0, skipped: 0
		};
		vi.mocked(api.downloadSessions.list).mockResolvedValue([session]);
		vi.mocked(api.downloadSessions.get).mockResolvedValue({session, items: []});

		try {
			const {container} = await mount(storageFetch(() => [{readonly: false}]), downloadsPanel.component);
			await act(() => openSubscriptionDownloads(session.id, true));
			expect(addPanel).toHaveBeenCalledWith('downloads');
			expect(api.downloadSessions.get).toHaveBeenCalledWith(session.id, expect.any(AbortSignal));
			expect(container.querySelector<HTMLSelectElement>('[aria-label="Filter work items"]')?.value).toBe('failed_error');
		} finally {
			useLayoutStore.setState({addPanel: store.addPanel});
		}
	});
});

describe('download item tree', () => {
	it('retries failed items from a collapsed session row', async () => {
		const session = {
			id: 3, name: 'Creator downloads', is_subscription: false, active: false,
			pending: 0, running: 0, completed: 1, failed: 2, canceled: 1, skipped: 0,
		};
		const clean = {...session, id: 4, name: 'Other downloads', failed: 0};
		vi.mocked(api.downloadSessions.list)
		.mockResolvedValueOnce([session, clean])
		.mockResolvedValue([{...session, failed: 0, pending: 2}, clean]);
		vi.mocked(api.downloadSessions.retryFailed).mockResolvedValue({queued: 2});

		const {container, host} = await mount(storageFetch(() => [{readonly: false}]), downloadsPanel.component);
		const button = buttonNamed(container, 'Retry all failed');
		const details = button.closest('details')!;
		expect(details.open).toBe(false);

		await act(() => button.click());

		expect(api.downloadSessions.retryFailed).toHaveBeenCalledExactlyOnceWith(session.id);
		expect(api.downloadSessions.get).not.toHaveBeenCalled();
		expect(details.open).toBe(false);
		expect(host.ui.toast).toHaveBeenCalledWith('Queued 2 failed items for retry.', {kind: 'success'});
		expect(buttonNamed(container, 'Retry all failed')).toBeUndefined();
	});

	it('draws one line per item and shows the records below a clicked item', async () => {
		const store = useLayoutStore.getState();
		useLayoutStore.setState({addPanel: vi.fn().mockReturnValue('downloads-panel')});
		const session = {
			id: 3, name: 'Creator downloads', is_subscription: false, active: false,
			pending: 0, running: 0, completed: 2, failed: 0, canceled: 0, skipped: 0
		};
		const item = (id: number, parent_id: number | null, url: string, records: number[]) => ({
			id, parent_id, status: 'completed', created_at: 0, finished_at: 0, error_message: null, url,
			tags: null, generator_invocation: null,
			record_ids: records.map((record_id) => ({record_id, imported_time: null, existing: null})),
		});
		vi.mocked(api.downloadSessions.list).mockResolvedValue([session]);
		vi.mocked(api.downloadSessions.get).mockResolvedValue({
			session,
			items: [item(1, null, 'https://example.test/user/1', []), item(2, 1, 'https://example.test/post/2?p=1', [7])],
		});

		try {
			const {container, host} = await mount(storageFetch(() => [{readonly: false}]), downloadsPanel.component);
			await act(() => openSubscriptionDownloads(session.id, false));
			await act(async () => {
			});

			const rows = () => [...container.querySelectorAll('.download-tree-row')];
			expect(rows().map((row) => row.textContent)).toEqual(['▸example.test/user/11 below#7CompletedRetry']);

			await act(() => container.querySelector<HTMLButtonElement>('.download-tree-twisty')!.click());
			expect(rows()).toHaveLength(2);

			const child = rows()[1]!.querySelector<HTMLButtonElement>('.download-tree-url')!;
			expect(child.textContent).toBe('example.test/post/2?p=1');
			await act(() => child.click());
			expect(host.results.set).toHaveBeenCalledWith({
				ids: Int32Array.from([7]), queryMs: 0, query: ['download: example.test/post/2?p=1'],
			});
			expect(rows()[1]!.classList.contains('is-selected')).toBe(true);
		} finally {
			useLayoutStore.setState({addPanel: store.addPanel});
		}
	});
});

function buttonNamed(container: HTMLElement, name: string): HTMLButtonElement {
	return [...container.querySelectorAll('button')].find(button => button.textContent === name)!;
}

describe('import failure reasons', () => {
	it.each([
		{status: 400, body: 'All clusters are read-only', reason: 'All clusters are read-only'},
		{
			status: 503,
			body: 'No writable cluster has a verified identity',
			reason: 'No writable cluster has a verified identity'
		},
		{status: 500, body: JSON.stringify({error: 'Disk full'}), reason: 'Disk full'},
		{status: 200, body: JSON.stringify({status: 4, reason: 'unknown mime'}), reason: 'unknown mime'},
	])('shows the server reason for status $status: $reason', async ({status, body, reason}) => {
		const {container} = await mount(storageFetch(() => [{readonly: false}], () => new Response(body, {status})));
		await dropFile(container);
		const message = container.querySelector('.import-row.state-error .import-reason')!.textContent!;
		expect(message).toContain(reason);
		expect(message).toContain('image.png');
		expect(message).toContain('POST /file/import');
		expect(message).toContain(`HTTP ${status}`);
		expect(container.textContent).toContain('1 failed');
	});
});

it('reports a browser upload failure with filename and request context', async () => {
	const {container} = await mount(storageFetch(() => [{readonly: false}], () => {
		throw new TypeError('NetworkError when attempting to fetch resource.');
	}));
	await dropFile(container);
	const message = container.querySelector('.import-reason')!.textContent!;
	expect(message).toContain('image.png');
	expect(message).toContain('POST /file/import');
	expect(message).toContain('No HTTP response was received');
	expect(message).toContain('local file');
	expect(message).toContain('NetworkError when attempting to fetch resource.');
});

it('imports nested folders as individual files while displaying and uploading only the basename', async () => {
	const fetch = storageFetch(() => [{readonly: false}]);
	const {container} = await mount(fetch);
	const file = new File(['bytes'], 'image.jpg');
	const child = {
		name: 'image.jpg',
		isFile: true,
		isDirectory: false,
		file: (resolve: (file: File) => void) => resolve(file)
	};
	const directory = {
		name: 'artist', isFile: false, isDirectory: true, createReader: () => {
			let read = false;
			return {
				readEntries: (resolve: (entries: unknown[]) => void) => {
					resolve(read ? [] : [child]);
					read = true;
				}
			};
		}
	};
	const drop = new Event('drop', {bubbles: true, cancelable: true});
	Object.defineProperty(drop, 'dataTransfer', {
		value: {
			items: [{kind: 'file', webkitGetAsEntry: () => directory}],
			files: []
		}
	});
	await act(() => container.querySelector('.import-drop')!.dispatchEvent(drop));
	expect(fetch.mock.calls.some(([path]) => path === '/file/import?filename=image.jpg')).toBe(true);
	expect(container.querySelector('.import-row-head .grow')!.textContent).toBe('image.jpg');
	expect(container.querySelector('.import-row-head .grow')!.textContent).not.toContain('artist/');
});
