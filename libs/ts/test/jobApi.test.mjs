import assert from 'node:assert/strict';
import test from 'node:test';
import {IDHANLibrary} from '../dist/index.js';

test('manual vacuum submits a bodyless job and preserves its ID', async t => {
    const client = new IDHANLibrary({host: 'https://example.invalid', api_key: ''});
    t.mock.method(globalThis, 'fetch', async (url, init) => {
        assert.equal(String(url), 'https://example.invalid/jobs/database/vacuum');
        assert.equal(init.method, 'POST');
        assert.equal(init.body, undefined);
        return new Response('{"job_id":9007199254740993}');
    });
    assert.equal(await client.jobApi.vacuumDatabase(), 9007199254740993n);
});
