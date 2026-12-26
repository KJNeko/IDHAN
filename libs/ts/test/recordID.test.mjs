import assert from 'node:assert/strict';
import test from 'node:test';
import {IDHANLibrary} from '../dist/index.js';

test('record IDs preserve every safe integer above the 32-bit range', () => {
    const client = new IDHANLibrary({host: 'https://example.invalid', api_key: ''});
    for (const id of [2 ** 31, 2 ** 32 + 1, Number.MAX_SAFE_INTEGER])
        assert.equal(client.record(id).id, id);
    for (const id of [0, -1, 1.5, Number.MAX_SAFE_INTEGER + 1])
        assert.throws(() => client.record(id), RangeError);
});
