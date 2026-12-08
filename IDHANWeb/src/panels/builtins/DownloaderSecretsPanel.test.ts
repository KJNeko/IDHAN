import {describe, expect, it} from 'vitest';
import {fieldsToSecrets, normalizeSecretDomain} from './DownloaderSecretsPanel';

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
