import {act, createElement} from 'react';
import {createRoot} from 'react-dom/client';
import {describe, expect, it, vi} from 'vitest';
import {api} from '../../api/client';
import type {PanelProps} from '../../host/types';
import {downloaderSecretsPanel, fieldsToSecrets, normalizeSecretDomain} from './DownloaderSecretsPanel';

Object.assign(globalThis, {IS_REACT_ACT_ENVIRONMENT: true});

describe('downloader secrets helpers', () => {
	it('canonicalizes hostnames without guessing a parent domain', () => {
		expect(normalizeSecretDomain('EXAMPLE.co.uk.')).toBe('example.co.uk');
		expect(normalizeSecretDomain('sub.example.co.uk')).toBe('sub.example.co.uk');
		expect(normalizeSecretDomain('bücher.example')).toBe('xn--bcher-kva.example');
	});

	it('rejects URLs and ports', () => {
		expect(() => normalizeSecretDomain('https://e621.net')).toThrow();
		expect(() => normalizeSecretDomain('e621.net:443')).toThrow();
		expect(() => normalizeSecretDomain('')).toThrow();
	});

	it('drops unnamed fields and rejects duplicates', () => {
		expect(fieldsToSecrets([{key: ' token ', value: 'a'}, {key: '', value: 'ignored'}])).toEqual({token: 'a'});
		expect(() => fieldsToSecrets([{key: 'token', value: 'a'}, {key: 'token', value: 'b'}])).toThrow();
	});
});

it('starts OAuth in the provider tab and submits the callback against the same attempt', async () => {
	const hostname = 'fixture.example';
	const authorizationUrl = 'https://auth.fixture.example/sign-in';
	const callbackUrl = 'https://auth.fixture.example/callback';
	vi.spyOn(api.downloader, 'secrets').mockResolvedValue({hostnames: [hostname]});
	vi.spyOn(api.downloader, 'oauthProviders').mockResolvedValue([{parser: 'fixture', hostname}]);
	const start = vi.spyOn(api.downloader, 'startOAuth')
	.mockResolvedValue({id: 'attempt', authorization_url: authorizationUrl, callback_url: callbackUrl});
	const complete = vi.spyOn(api.downloader, 'completeOAuth').mockResolvedValue({hostname});
	const host = {ui: {toast: vi.fn()}} as unknown as PanelProps['host'];
	const view = document.createElement('div');
	document.body.append(view);
	const root = createRoot(view);
	try {
		await act(() => root.render(createElement(downloaderSecretsPanel.component, {host})));
		const button = [...view.querySelectorAll('button')].find((entry) => entry.textContent === 'Start OAuth sign-in');
		await act(() => button!.click());
		expect(start).toHaveBeenCalledWith('fixture');
		expect(view.querySelector('a')?.getAttribute('href')).toBe(authorizationUrl);

		const form = view.querySelector<HTMLFormElement>('section form')!;
		const input = form.querySelector('input')!;
		const callback = `${callbackUrl}?code=example`;
		await act(() => {
			Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value')!.set!.call(input, callback);
			input.dispatchEvent(new Event('input', {bubbles: true}));
		});
		await act(() => form.dispatchEvent(new Event('submit', {bubbles: true, cancelable: true})));
		expect(complete).toHaveBeenCalledWith('attempt', callback);
		expect(view.querySelector('section form')).toBeNull();
	} finally {
		await act(() => root.unmount());
		view.remove();
		vi.restoreAllMocks();
	}
});
