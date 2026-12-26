import assert from 'node:assert/strict';
import test from 'node:test';
import {IDHANLibrary} from '../dist/index.js';

test('search sends filters in the body and returns ordered IDs', async t => {
    const client = new IDHANLibrary({host: 'https://example.invalid', api_key: ''});
    const filters = {tags: ['cat'], offset: 10, limit: 2};
    t.mock.method(globalThis, 'fetch', async (url, init) => {
        assert.equal(String(url), 'https://example.invalid/search');
        assert.equal(init.method, 'POST');
        assert.deepEqual(JSON.parse(init.body), filters);
        return new Response('[42,17]');
    });
    assert.deepEqual(await client.search(filters), [42, 17]);
});
