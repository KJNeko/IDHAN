import {afterEach, beforeEach, expect, it, vi} from 'vitest';
import {ApiError, api, readApiError, setKey} from './client';

const fetchMock = vi.fn<typeof fetch>();

beforeEach(() => {
	fetchMock.mockReset();
	setKey(null);
	vi.stubGlobal('fetch', fetchMock);
});
afterEach(() => vi.unstubAllGlobals());

it('preserves a plain-text rejection', async () => {
	const reason = 'Unable to schedule URL: No parser accepts URL: https://example.com/unmatched';
	fetchMock.mockResolvedValue(new Response(reason, {status: 400, headers: {'Content-Type': 'text/plain'}}));
	await expect(api.downloadSessions.add(3, {urls: ['https://example.com/unmatched']}))
	.rejects.toMatchObject({name: 'ApiError', status: 400, message: reason, body: reason});
});

it('keeps JSON error messages and their structured body', async () => {
	const body = {error: 'URL must be a string', field: 'url'};
	fetchMock.mockResolvedValue(Response.json(body, {status: 400}));
	await expect(api.downloadSessions.add(3, {urls: ['bad']})).rejects.toMatchObject({
		status: 400, message: body.error, body,
	});
});

it.each(['', ' \n\t ', 'null', '{}'])('falls back to request and status when the body has no reason: %j', async (body) => {
	fetchMock.mockResolvedValue(new Response(body, {status: 400}));
	await expect(api.downloadSessions.add(3, {urls: ['bad']})).rejects.toMatchObject({
		status: 400, message: 'POST /downloader/session/3/add → 400',
	});
});

it('shares response error decoding with panels using host fetch', async () => {
	const error = await readApiError(new Response('  URL is too long\n', {status: 400}), 'POST /records/3/urls/add');
	expect(error).toBeInstanceOf(ApiError);
	expect(error.message).toBe('URL is too long');
	expect(error.body).toBe('  URL is too long\n');
});

it('keeps successful JSON and empty responses unchanged', async () => {
	fetchMock.mockResolvedValueOnce(Response.json({id: 7}, {status: 201}));
	await expect(api.downloadSessions.create('Downloads')).resolves.toEqual({id: 7});
	fetchMock.mockResolvedValueOnce(new Response(null, {status: 202}));
	await expect(api.downloadSessions.add(7, {urls: ['https://example.com/a']})).resolves.toBeUndefined();
});
