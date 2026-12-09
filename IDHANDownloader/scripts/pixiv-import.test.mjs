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

function host(respond) {
    const requests = [];
    const imports = [];
    const stored = new Set();
    const session = {
        domain, options: {}, isSubscription: false, kv: new Map(),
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
        async import(file, metadata) {
            imports.push({file, metadata});
        },
        async urlInfo(url) {
            return {imported: stored.has(url)};
        },
    };
    return {parser: new Pixiv(session), session, requests, imports, stored};
}

const artistPages = url => {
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
};

test('artist imports deduplicate IDs and resolve exact originals through the web AJAX API', async () => {
    const {parser, session, requests, imports} = host(artistPages);

    await parser.user(input, session);
    assert.equal(requests.length, 4);
    assert.deepEqual(imports.map(({file}) => file.url), [original('101'), original('102', 0, 'jpg')]);
    assert.ok(imports.every(({file}) => file.referer.startsWith(`${domain}/artworks/`)));
});

test('subscription runs skip artworks whose files are already stored', async () => {
    const {parser, session, requests, imports, stored} = host(artistPages);
    await parser.user(input, session);

    session.isSubscription = true;
    for (const {file} of imports) stored.add(file.url);
    imports.length = 0;
    requests.length = 0;

    await parser.user(input, session);
    assert.equal(imports.length, 0);
    assert.deepEqual(requests.map(url => url.pathname), [`${profile}/all`]);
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
});

test('HTTP 429 stops an artist import instead of collecting it as a failed artwork', async () => {
    const {parser, session, requests, imports} = host(url =>
        url.pathname === `${profile}/all` ? json({illusts: {'101': null, '102': null}}) : response({}, 429));

    await assert.rejects(parser.user(input, session), /HTTP 429/);
    assert.equal(requests.length, 2);
    assert.equal(imports.length, 0);
});
