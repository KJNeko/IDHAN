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
const appArtwork = (id, fields) => ({
    id, title: `Artwork ${id}`, user: {id: '11', name: 'Artist'}, type: 'illust',
    page_count: 1, tags: [{name: 'tag'}], meta_single_page: {original_image_url: original(id)}, ...fields,
});

function host(respond, options = {}) {
    const requests = [];
    const imports = [];
    const stored = new Set();
    const session = {
        domain, options, isSubscription: false, kv: new Map(), secrets: {},
        async request(request) {
            const url = new URL(request.url);
            requests.push(url);
            const artworkId = url.searchParams.get('illust_id') ?? url.pathname.split('/')[3];
            const referer = url.pathname.startsWith(profile)
                ? `${domain}/users/11/illustrations`
                : `${domain}/artworks/${artworkId}`;
            if (url.hostname === 'app-api.pixiv.net') {
                assert.equal(request.headers.Authorization, 'Bearer test-token');
                assert.match(request.headers['User-Agent'], /^PixivIOSApp\//);
                assert.equal(request.preserveUserAgent, true);
            } else {
                assert.equal(request.referer, referer);
                assert.equal(request.headers?.Authorization, undefined);
            }
            return respond(url);
        },
        async import(file, metadata) {
            imports.push({file, metadata});
        },
        async urlInfo(url) {
            return {imported: stored.has(url)};
        },
    };
    return {parser: new Pixiv(session), session, requests, imports, stored};
}

test('OAuth is the default, supplies exact originals and skips locally stored work', async () => {
    const {parser, session, requests, imports, stored} = host(url => {
        assert.equal(url.pathname, '/v1/user/illusts');
        assert.equal(url.searchParams.get('user_id'), '11');
        if (url.searchParams.has('offset')) {
            return response({
                illusts: [appArtwork('102', {
                    type: 'manga', page_count: 2,
                    meta_pages: [original('102'), original('102', 1, 'jpg')].map(original => ({image_urls: {original}})),
                })]
            });
        }
        return response({illusts: [appArtwork('101')], next_url: `${url.href}&offset=30`});
    });
    session.secrets.access_token = 'test-token';

    await parser.user(input, session);
    assert.deepEqual(imports.map(({file}) => file.url), [original('101'), original('102'), original('102', 1, 'jpg')]);
    assert.ok(imports.every(({file}) => file.referer === 'https://app-api.pixiv.net/'));
    assert.equal(requests.length, 2);

    session.isSubscription = true;
    for (const {file} of imports) stored.add(file.url);
    imports.length = 0;
    await parser.user(input, session);
    assert.equal(imports.length, 0);
});

test('AJAX artist imports deduplicate IDs and resolve exact originals without batching', async () => {
    const {parser, session, requests, imports} = host(url => {
        switch (url.pathname) {
            case `${profile}/all`:
                return json({illusts: {'101': null}, manga: {'101': null, '102': null}});
            case '/ajax/illust/101':
                return json(summary('101'));
            case '/ajax/illust/101/pages':
                return json([{urls: {original: original('101')}}]);
            case '/ajax/illust/102':
                return json(summary('102', {urls: {original: original('102', 0, 'jpg')}}));
            default:
                assert.fail(`Unexpected request ${url}`);
        }
    }, {oauth: false});

    await parser.user(input, session);
    assert.equal(requests.length, 4);
    assert.deepEqual(imports.map(({file}) => file.url), [original('101'), original('102', 0, 'jpg')]);
});

test('unavailable OAuth artwork falls back to the touch endpoint and exact AJAX pages', async () => {
    const {parser, session, requests, imports} = host(url => {
        switch (url.pathname) {
            case '/v1/illust/detail':
                return response({error: {message: 'Artwork unavailable'}}, 404);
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
    }, {oauth: true});
    session.secrets.access_token = 'test-token';
    await parser.post({domain, params: {id: '101'}}, session);
    assert.equal(requests.length, 3);
    assert.deepEqual(imports.map(({file}) => file.url), [original('101')]);
});

test('missing or rejected OAuth and HTTP 429 stop before AJAX fallback', async () => {
    for (const [status, message] of [[401, /authorization required/], [429, /HTTP 429/]]) {
        const {parser, session, requests, imports} = host(() => response({}, status), {oauth: true});
        await assert.rejects(parser.user(input, session), /authorization required/);
        assert.equal(requests.length, 0);

        session.secrets.access_token = 'test-token';
        await assert.rejects(parser.user(input, session), message);
        assert.equal(requests.length, 1);
        assert.equal(imports.length, 0);
    }
});
