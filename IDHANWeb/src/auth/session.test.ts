import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest';
import {getKey, setKey} from '../api/client';
import {InvalidKeyError, login, restore} from './session';

const fetchMock = vi.fn<typeof fetch>();

function sentKey(call: number): string | null {
	const init = fetchMock.mock.calls[call]?.[1];
	return new Headers(init?.headers).get('X-API-Key');
}

beforeEach(() => {
	fetchMock.mockReset();
	localStorage.clear();
	setKey(null);
	vi.stubGlobal('fetch', fetchMock);
});
afterEach(() => vi.unstubAllGlobals());

describe('restore', () => {
	it('signs in without a key when the server has auth disabled', async () => {
		fetchMock.mockImplementation(async () => Response.json({}));
		await expect(restore()).resolves.toEqual({key: null});
		expect(sentKey(0)).toBeNull();
	});

	it('keeps a stored key the server still accepts', async () => {
		localStorage.setItem('idhan.api_key', 'abc');
		fetchMock.mockImplementation(async () => Response.json({}));
		await expect(restore()).resolves.toEqual({key: 'abc'});
		expect(sentKey(0)).toBe('abc');
		expect(getKey()).toBe('abc');
	});

	it('asks for a key when the server requires one', async () => {
		localStorage.setItem('idhan.api_key', 'stale');
		fetchMock.mockImplementation(async () => new Response('Invalid API Key', {status: 401}));
		await expect(restore()).resolves.toBeNull();
		expect(fetchMock).toHaveBeenCalledTimes(2);
		expect(localStorage.getItem('idhan.api_key')).toBeNull();
	});
});

describe('login', () => {
	it('lets the server judge any key, including an empty one', async () => {
		fetchMock.mockImplementation(async () => Response.json({}));
		await expect(login('  not-hex  ')).resolves.toEqual({key: 'not-hex'});
		await expect(login('')).resolves.toEqual({key: null});
		expect(sentKey(1)).toBeNull();
	});

	it('reports a rejected key', async () => {
		fetchMock.mockResolvedValue(new Response('Invalid API Key', {status: 401}));
		await expect(login('bad')).rejects.toBeInstanceOf(InvalidKeyError);
	});
});
