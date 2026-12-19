import assert from 'node:assert/strict';
import test from 'node:test';
import {build} from 'esbuild';

const bundle = await build({
    entryPoints: ['premade/pixiv/index.ts'],
    bundle: true,
    target: 'es2022',
    format: 'esm',
    write: false,
});
const {default: Pixiv} = await import(`data:text/javascript;base64,${Buffer.from(bundle.outputFiles[0].contents).toString('base64')}`);

const domain = 'https://www.pixiv.net';
const input = {domain, params: {id: '11'}};
const profile = '/ajax/user/11/profile';
const original = (id, page = 0, extension = 'png') =>
    `https://i.pximg.net/img-original/img/2022/08/11/23/46/14/${id}_p${page}.${extension}`;
const summary = (id, fields) => ({
    id, title: `Artwork ${id}`, userId: '11', userName: 'Artist', illustType: 0,
    pageCount: 1, tags: ['tag'], url: 'https://i.pximg.net/img-master/thumbnail.jpg', ...fields,
});
const response = (body, status = 200) => ({status, body: JSON.stringify(body)});
const json = (body, error = false, message = '') => response({error, message, body});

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

function host(respond, {subscriptionKv, isSubscription = false} = {}) {
    const requests = [];
    const imports = [];
    const followed = [];
    const session = {
        domain, options: {}, isSubscription, subscriptionKv,
        async request(request) {
            const url = new URL(request.url);
            requests.push(url);
            const artworkId = url.searchParams.get('illust_id') ?? url.pathname.split('/')[3];
            const referer = url.pathname.startsWith(profile)
                ? `${domain}/users/11/illustrations`
                : `${domain}/artworks/${artworkId}`;
            assert.equal(url.hostname, 'www.pixiv.net');
            assert.equal(request.referer, referer);
            assert.equal(request.headers?.Authorization, undefined);
            return respond(url);
        },
        async queueFollow(options) {
            followed.push(options.url);
        },
        async import(file, metadata) {
            imports.push({file, metadata});
        },
    };
    return {parser: new Pixiv(session), session, requests, imports, followed};
}

const artistProfile = url => {
    assert.equal(url.pathname, `${profile}/all`);
    return json({illusts: {'101': null}, manga: {'101': null, '102': null}});
};
const artworkUrl = id => `${domain}/artworks/${id}`;

test('artist runs queue one follow per deduplicated artwork from a single profile request', async () => {
    const {parser, session, requests, imports, followed} = host(artistProfile);

    await parser.user(input, session);
    assert.equal(requests.length, 1);
    assert.deepEqual(followed, [artworkUrl('101'), artworkUrl('102')]);
    assert.equal(imports.length, 0);
});

test('subscription checks skip artworks listed by an earlier scan and record the new listing', async () => {
    const subscriptionKv = subscriptionStore({seenArtworkIds: ['101']});
    const {parser, session, followed} = host(artistProfile, {subscriptionKv, isSubscription: true});

    await parser.user(input, session);
    assert.deepEqual(followed, [artworkUrl('102')]);
    assert.deepEqual(subscriptionKv.entries.get('seenArtworkIds'), ['101', '102']);

    followed.length = 0;
    await parser.user(input, session);
    assert.deepEqual(followed, []);
});

test('subscription syncs queue every artwork but still record the listing', async () => {
    const subscriptionKv = subscriptionStore({seenArtworkIds: ['101', '102']});
    const {parser, session, followed} = host(artistProfile, {subscriptionKv});

    await parser.user(input, session);
    assert.deepEqual(followed, [artworkUrl('101'), artworkUrl('102')]);
    assert.deepEqual(subscriptionKv.entries.get('seenArtworkIds'), ['101', '102']);
});

test('post imports use the touch endpoint and exact AJAX pages', async () => {
    const {parser, session, requests, imports} = host(url => {
        switch (url.pathname) {
            case '/touch/ajax/illust/details':
                assert.equal(url.searchParams.get('illust_id'), '101');
                return json({
                    illust_details: {
                        id: '101', title: 'Artwork 101', page_count: '1',
                        url_big: 'https://i.pximg.net/img-master/img/2022/08/11/23/46/14/101_p0_master1200.jpg',
                        author_details: {user_id: '11', user_name: 'Artist', user_account: 'artist'},
                    }
                });
            case '/ajax/illust/101/pages':
                return json([{urls: {original: original('101')}}]);
            default:
                assert.fail(`Unexpected request ${url}`);
        }
    });
    await parser.post({domain, params: {id: '101'}}, session);
    assert.equal(requests.length, 2);
    assert.deepEqual(imports.map(({file}) => file.url), [original('101')]);
    assert.equal(imports[0].file.referer, artworkUrl('101'));
    assert.ok(imports[0].metadata.tags.pixiv.includes('pixiv id:11'));
});

test('fallback imports tag every page with the numeric artist ID', async () => {
    const {parser, session, imports} = host(url => {
        switch (url.pathname) {
            case '/touch/ajax/illust/details':
                return response({}, 404);
            case '/ajax/illust/101':
                return json(summary('101', {userId: 42, pageCount: 2}));
            case '/ajax/illust/101/pages':
                return json([0, 1].map(page => ({urls: {original: original('101', page)}})));
            default:
                assert.fail(`Unexpected request ${url}`);
        }
    });

    await parser.post({domain, params: {id: '101'}}, session);
    assert.equal(imports.length, 2);
    for (const {metadata} of imports) {
        assert.ok(metadata.tags.pixiv.includes('pixiv id:42'));
        assert.equal(metadata.metadata.authorId, '42');
    }
});

test('a Pixiv account name cannot substitute for a numeric artist ID', async () => {
    const {parser, session, imports} = host(() => json(summary('101', {userId: 'user_example'})));

    await assert.rejects(parser.post({domain, params: {id: '101'}}, session), /userId/);
    assert.equal(imports.length, 0);
});

test('HTTP 429 on a post stops before falling back to the AJAX artwork endpoint', async () => {
    const {parser, session, requests, imports} = host(() => response({}, 429));

    await assert.rejects(parser.post({domain, params: {id: '101'}}, session), /HTTP 429/);
    assert.equal(requests.length, 1);
    assert.equal(imports.length, 0);
});
