import assert from 'node:assert/strict';
import test from 'node:test';
import {IDHANLibrary} from '../dist/index.js';

test('history preserves exact byte totals and accepts older responses', async t => {
    const client = new IDHANLibrary({host: 'https://example.invalid', api_key: ''});
    t.mock.method(globalThis, 'fetch', async () => new Response(
        '{"days":[{"day":"2026-01-01","imported":1,"imported_size":9007199254740993,"deleted":0,"total":1,"total_size":9007199254740993},' +
        '{"day":"2026-01-02","imported":0,"imported_size":0,"deleted":1,"total":0}]}'
    ));
    const {days} = await client.importHistory();
    assert.equal(days[0].total_size, 9007199254740993n);
    assert.equal(days[1].total_size, undefined);
});
