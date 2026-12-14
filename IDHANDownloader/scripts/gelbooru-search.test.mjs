import assert from 'node:assert/strict';
import test from 'node:test';
import {build} from 'esbuild';

const bundle = await build({
    entryPoints: ['premade/gelbooru/index.ts'],
    bundle: true,
    target: 'es2022',
    format: 'esm',
    write: false,
});
const {default: Gelbooru} = await import(`data:text/javascript;base64,${Buffer.from(bundle.outputFiles[0].contents).toString('base64')}`);

globalThis.idhan = {
    parseHttpUrl(input) {
        return URL.canParse(input) ? new URL(input).href : null;
    },
};

const domain = 'https://gelbooru.com';
const input = {domain, params: {tags: 'cat'}};
const postIds = Array.from({length: 250}, (_, index) => 250 - index);
const fileUrl = id => `https://img.gelbooru.com/images/${id}.jpg`;

function subscriptionStore(values = {}) {
    const entries = new Map(Object.entries(values));
    return {
        entries,
        async get(key) {
            return entries.get(key);
        },
        async set(key, value) {
            entries.set(key, structuredClone(value));
        },
        async delete(key) {
            return entries.delete(key);
        },
    };
}

function searchPage(url) {
    const tags = url.searchParams.get('tags').split(' ');
    const before = tags.find(tag => tag.startsWith('id:<'));
    const limit = before === undefined ? Infinity : Number(before.slice(4));
    const posts = postIds.filter(id => id < limit).slice(0, 100).map(id => ({id, file_url: fileUrl(id)}));
    return {status: 200, body: JSON.stringify({post: posts})};
}

function host({subscriptionKv, isSubscription = false, respond = searchPage, options = {}} = {}) {
    const requests = [];
    const imported = [];
    const session = {
        domain, options, secrets: {apiKey: 'key', userID: '1'}, kv: new Map(), isSubscription, subscriptionKv,
        async request(request) {
            const url = new URL(request.url);
            requests.push(url);
            assert.equal(url.searchParams.get('s'), 'post');
            return respond(url, requests.length);
        },
        async queueFollow() {
            assert.fail('Search posts have no sources to follow');
        },
        async import(file, metadata) {
            imported.push(Number(metadata.metadata.postId));
            return {status: async () => ({state: 'completed', succeeded: true})};
        },
    };
    return {parser: new Gelbooru(session), session, requests, imported};
}

test('syncs page through every result and records the newest post', async () => {
    const subscriptionKv = subscriptionStore();
    const {parser, session, requests, imported} = host({subscriptionKv});

    await parser.search(input, session);
    assert.equal(requests.length, 3);
    assert.deepEqual(imported, postIds);
    assert.equal(subscriptionKv.entries.get('newestPostId'), '250');
});

test('checks only queue posts newer than the recorded newest post', async () => {
    const subscriptionKv = subscriptionStore({newestPostId: '240'});
    const {parser, session, requests, imported} = host({subscriptionKv, isSubscription: true});

    await parser.search(input, session);
    assert.equal(requests.length, 1);
    assert.deepEqual(imported, postIds.slice(0, 10));
    assert.equal(subscriptionKv.entries.get('newestPostId'), '250');
});

test('checks with nothing new import nothing and keep the recorded newest post', async () => {
    const subscriptionKv = subscriptionStore({newestPostId: '250'});
    const {parser, session, requests, imported} = host({subscriptionKv, isSubscription: true});

    await parser.search(input, session);
    assert.equal(requests.length, 1);
    assert.deepEqual(imported, []);
    assert.equal(subscriptionKv.entries.get('newestPostId'), '250');
});

test('checks without a recorded newest post page through every result and then record one', async () => {
    const subscriptionKv = subscriptionStore();
    const {parser, session, requests, imported} = host({subscriptionKv, isSubscription: true});

    await parser.search(input, session);
    assert.equal(requests.length, 3);
    assert.deepEqual(imported, postIds);
    assert.equal(subscriptionKv.entries.get('newestPostId'), '250');
});

test('a failed run records nothing', async () => {
    const subscriptionKv = subscriptionStore();
    const {parser, session} = host({
        subscriptionKv,
        respond: (url, count) => count === 1 ? searchPage(url) : {status: 500, body: ''},
    });

    await assert.rejects(parser.search(input, session), /HTTP 500/);
    assert.equal(subscriptionKv.entries.has('newestPostId'), false);
});

test('legacy page limits cannot truncate a subscription check', async () => {
    const subscriptionKv = subscriptionStore({newestPostId: '25'});
    const {parser, session, requests, imported} = host({
        subscriptionKv, isSubscription: true, options: {seenStopCount: 20, pageLimit: 1, followSource: true},
    });

    assert.equal(parser.followSource, true);
    await parser.search(input, session);
    assert.equal(requests.length, 3);
    assert.deepEqual(imported, postIds.filter(id => id > 25));
    assert.equal(subscriptionKv.entries.get('newestPostId'), '250');
});
