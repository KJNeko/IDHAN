import test from 'node:test';
import assert from 'node:assert/strict';
import {IDHANClient} from '../dist/index.js';

function setup(t) {
    const sockets = [];
    const original = globalThis.WebSocket;
    t.mock.timers.enable({apis: ['setTimeout']});
    globalThis.WebSocket = class {
        sent = [];

        constructor() {
            sockets.push(this);
        }

        send(text) {
            this.sent.push(text);
        }

        close() {
            this.onclose();
        }

        receive(data) {
            this.onmessage({data});
        }

        async auth(resumed = false) {
            this.onopen();
            const request = JSON.parse(this.sent[0]);
            this.receive(JSON.stringify({type: 'auth', uid: request.uid, authed: true, session_id: 'one', resumed}));
            await Promise.resolve();
            return request;
        }
    };
    const client = new IDHANClient({host: 'https://example.test'});
    t.after(() => {
        client.close();
        globalThis.WebSocket = original;
    });
    return {client, sockets, stream: client.event_stream};
}

test('pause cancels retries, drops stale callbacks and restores only current interests', async t => {
    const {client, sockets, stream} = setup(t);
    await sockets[0].auth();
    const pending = client.sessions.watchItems(42, true);
    stream.pause();
    await pending;
    await client.sessions.watchItems(42, false);
    await client.sessions.watchItems(5, true);
    await client.sessions.watchItems(5, true);
    client.log.subscribe('warning');
    sockets[0].receive('{"type":"session_created","session_id":42}');
    assert.equal(client.sessions.sessions[42], undefined);
    t.mock.timers.tick(60000);
    assert.equal(sockets.length, 1);
    stream.resume();
    stream.resume();
    assert.equal(sockets.length, 2);
    assert.equal((await sockets[1].auth()).session_id, undefined);
    const requests = sockets[1].sent.slice(1).map(text => JSON.parse(text));
    assert.deepEqual(requests.map(r => r.type), ['subscribe_logs', 'subscribe']);
    assert.equal(requests[1].session_id, 5);
    assert.deepEqual(requests[1].events, ['item_added', 'item_status', 'item_records']);
    client.close();
    stream.resume();
    t.mock.timers.tick(60000);
    assert.equal(sockets.length, 2);
});

test('unexpected disconnect replays from the exact uint64 cursor and resets on fresh auth', async t => {
    const {sockets} = setup(t);
    await sockets[0].auth();
    sockets[0].receive('{"seq":9007199254740993,"type":"snapshot","events":[]}');
    sockets[0].close();
    t.mock.timers.tick(3000);
    const request = await sockets[1].auth();
    assert.equal(request.session_id, 'one');
    assert.match(sockets[1].sent[0], /"seq":9007199254740993}/);
    sockets[1].close();
    t.mock.timers.tick(3000);
    assert.equal((await sockets[2].auth(true)).seq, 0);
});

test('changing interests while reconnecting abandons the obsolete session', async t => {
    const {client, sockets} = setup(t);
    await sockets[0].auth();
    sockets[0].close();
    t.mock.timers.tick(3000);
    sockets[1].onopen();
    await client.workers.watch(true);
    assert.equal((await sockets[2].auth()).session_id, undefined);
    assert.deepEqual(JSON.parse(sockets[2].sent[1]).events, ['worker_stats']);
});

test('pausing during retry prevents reconnect until requested', async t => {
    const {stream, sockets} = setup(t);
    sockets[0].close();
    stream.pause();
    t.mock.timers.tick(60000);
    assert.equal(sockets.length, 1);
    stream.resume();
    await sockets[1].auth();
    assert.equal((await stream.ready).authed, true);
});

test('a failed handshake retains the cursor and resync rebuilds shared watches once', async t => {
    const {client, sockets} = setup(t);
    await sockets[0].auth();
    const watch = client.sessions.subscribe(['session_counts'], 7, 'first');
    const {uid} = JSON.parse(sockets[0].sent[1]);
    sockets[0].receive('{"seq":39,"type":"snapshot","events":[]}');
    sockets[0].receive(JSON.stringify({type: 'subscribed', uid}));
    await watch;
    await client.sessions.subscribe(['session_counts'], 7, 'second');
    sockets[0].close();
    t.mock.timers.tick(3000);
    sockets[1].onopen();
    sockets[1].close();
    t.mock.timers.tick(3000);
    assert.equal(sockets.length, 2);
    t.mock.timers.tick(3000);
    assert.equal((await sockets[2].auth(true)).seq, 39);
    assert.equal(sockets[2].sent.length, 1);
    sockets[2].receive('{"seq":60,"type":"resync"}');
    assert.equal(sockets[2].sent.length, 2);
    assert.equal(JSON.parse(sockets[2].sent[1]).session_id, 7);
});

test('progress snapshots and subsequent updates use run totals without loading items', async t => {
    const {client, sockets} = setup(t);
    const [socket] = sockets;
    await socket.auth();
    const watch = client.sessions.watchProgress(7, true);
    const request = JSON.parse(socket.sent.at(-1));
    assert.deepEqual(request.events, ['subscription_progress']);
    assert.equal(request.session_id, 7);
    const progress = {
        type: 'subscription_progress', session_id: 7, subscription_id: 42,
        run_id: 101, done: 8, total: 10, failed: 1
    };
    socket.receive(JSON.stringify({type: 'snapshot', events: [progress]}));
    socket.receive(JSON.stringify({type: 'subscribed', uid: request.uid}));
    await watch;
    assert.deepEqual(client.sessions.sessions[7].progress, progress);
    socket.receive(JSON.stringify({...progress, done: 9}));
    assert.equal(client.sessions.sessions[7].progress.done, 9);
    assert.deepEqual(client.sessions.sessions[7].items, {});
});

test('record watch precedes HTTP, merges concurrent links, limits previews and recovers after resync', async t => {
    const {client, sockets} = setup(t);
    const [socket] = sockets;
    await socket.auth();
    const reads = [];
    t.mock.method(client.subscriptionApi, 'records', (id, options, signal) =>
        new Promise(resolve => reads.push({id, options, signal, resolve})));
    const pages = [];
    const errors = [];
    const stop = client.sessions.followRecords(42, 7, {
        limit: 3, onRecords: ids => pages.push(ids), onError: e => errors.push(e)
    });
    const ack = async () => {
        const request = JSON.parse(socket.sent.at(-1));
        assert.deepEqual(request.events, ['subscription_records_added']);
        assert.equal(request.session_id, 7);
        socket.receive(JSON.stringify({type: 'subscribed', uid: request.uid}));
        await new Promise(resolve => setImmediate(resolve));
    };
    assert.equal(reads.length, 0);
    await ack();
    assert.equal(reads[0].id, 42);
    assert.deepEqual(reads[0].options, {limit: 3});
    const event = {type: 'subscription_records_added', session_id: 7, subscription_id: 42, record_ids: [3, 99]};
    socket.receive(JSON.stringify({...event, session_id: 8}));
    socket.receive(JSON.stringify({...event, subscription_id: 43}));
    assert.equal(pages.length, 0);
    socket.receive(JSON.stringify(event));
    reads[0].resolve([99, 12, 25]);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(pages.at(-1), [3, 99, 12]);
    socket.receive(JSON.stringify({...event, record_ids: [1]}));
    assert.deepEqual(pages.at(-1), [1, 3, 99]);
    assert.equal(client.sessions.sessions[7], undefined);
    socket.receive('{"type":"resync","seq":123}');
    await ack();
    assert.equal(reads.length, 2);
    stop();
    assert.ok(reads[1].signal.aborted);
    assert.equal(JSON.parse(socket.sent.at(-1)).type, 'unsubscribe');
    socket.receive(JSON.stringify(event));
    assert.deepEqual(pages.at(-1), [1, 3, 99]);
    assert.deepEqual(errors, []);
});

test('two consumers share a record watch, wait for acknowledgement and release independently', async t => {
    const {client, sockets} = setup(t);
    const [socket] = sockets;
    await socket.auth();
    const reads = t.mock.method(client.subscriptionApi, 'records', async () => [1]);
    const follow = () => client.sessions.followRecords(42, 7, {
        onRecords: () => {
        }, onError: assert.fail
    });
    const first = follow();
    const second = follow();
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(socket.sent.length, 2);
    assert.equal(reads.mock.callCount(), 0);
    socket.receive(JSON.stringify({type: 'subscribed', uid: JSON.parse(socket.sent[1]).uid}));
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(reads.mock.callCount(), 2);
    first();
    assert.equal(socket.sent.length, 2);
    second();
    assert.equal(JSON.parse(socket.sent[2]).type, 'unsubscribe');
});
