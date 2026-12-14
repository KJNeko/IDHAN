import assert from 'node:assert/strict';
import test from 'node:test';
import {IDHANLibrary, IDHANApiError} from '../dist/index.js';

const host = 'https://example.invalid';
const client = new IDHANLibrary({host: host + '/', api_key: 'test'});
const api = client.subscriptionApi;

test('subscription reads forward cancellation, limits and authentication', async t => {
    const controller = new AbortController();
    const {signal} = controller;
    const paths = [];
    t.mock.method(globalThis, 'fetch', async (url, init) => {
        assert.equal(init.headers.get('Authorization'), 'test');
        assert.equal(init.signal, signal);
        signal.throwIfAborted();
        paths.push(url.slice(host.length));
        return Response.json([{id: 1, items: [{record_ids: [1, 3, 4]}, {record_ids: [2, 4]}]}]);
    });
    assert.deepEqual((await api.newestGroupRecords(2, signal)).get(1), [4, 3]);
    await api.schedule(signal);
    await api.recommendations({limit: 1000}, signal);
    await api.records(7, {limit: 5}, signal);
    await api.records(7, {}, signal);
    assert.deepEqual(paths, ['/subscriptions?include_records=true&record_limit=2', '/subscriptions?include_records=false',
        '/subscriptions/recommendations?limit=1000', '/subscriptions/7/records?limit=5', '/subscriptions/7/records']);
    controller.abort();
    await assert.rejects(api.schedule(signal), {name: 'AbortError'});
});

test('subscription commands accept empty responses and propagate errors', async t => {
    const calls = [];
    t.mock.method(globalThis, 'fetch', async (url, init) => {
        assert.equal(init.method, 'POST');
        calls.push([url.slice(host.length), init.body && JSON.parse(init.body)]);
        return new Response(null, {status: 204});
    });
    await api.run(2);
    await api.updateGroup(1, {enabled: false});
    await api.add(1, {tag: 'cat'});
    await api.setRecommendationDisabled(3, true);
    assert.deepEqual(calls, [
        ['/subscriptions/2/run', undefined],
        ['/subscriptions/groups/1/update', {enabled: false}],
        ['/subscriptions/groups/1/add', {parameters: {tag: 'cat'}, enabled: true}],
        ['/subscriptions/recommendations/3/update', {disabled: true}]
    ]);
    globalThis.fetch.mock.mockImplementation(async () => Response.json({error: 'denied'}, {status: 403}));
    await assert.rejects(api.run(2), IDHANApiError);
});

test('native media and record sheet use the same authenticated record', async t => {
    const record = client.record(9);
    const headers = {Authorization: 'test'};
    assert.deepEqual(record.fileSource(), {uri: host + '/records/9/file', headers});
    assert.deepEqual(record.thumbnailSource(128), {uri: host + '/records/9/thumbnail?size=128', headers});
    t.mock.method(globalThis, 'fetch', async () => Response.json({
        record_id: 9, hashes: {sha256: 'hash'}, archive_ids: [], tags: [], urls: [], size: 123,
        extra: {original_name: 'file.png'}, future_field: false
    }));
    const info = await record.info();
    assert.equal(info.file.sizeBytes, 123n);
    assert.deepEqual(info.parserFields, [['original name', 'file.png']]);
    assert.deepEqual(info.otherFields, [['future field', 'false']]);
});
