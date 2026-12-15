import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';
import {build} from 'esbuild';

const bundle = await build({
    entryPoints: ['premade/mega/index.ts'],
    bundle: true,
    platform: 'browser',
    target: 'es2022',
    format: 'esm',
    write: false
});
const moduleUrl = 'data:text/javascript;base64,' + Buffer.from(bundle.outputFiles[0].contents).toString('base64');
const fixture = JSON.parse(fs.readFileSync(new URL('../tests/fixtures/mega-download.json', import.meta.url)));

const {default: Mega} = await import(moduleUrl);

function download(size, fetchRange, onImport) {
    const host = {
        options: {maxConnections: 2, maxChunkSize: 8},
        async fetch(url) {
            if (url.startsWith('https://g.api.mega.co.nz/')) {
                return Response.json([{at: fixture.at, s: size, g: 'https://download.test/file'}]);
            }
            return fetchRange(new URL(url).pathname.split('/').at(-1));
        },
        import: onImport,
    };
    const url = `https://mega.nz/file/example#${fixture.key}`;
    return new Mega(host).shared({url, domain: 'https://mega.nz', params: {}}, host);
}

test('MEGA rejects invalid sizes before staging a download', async t => {
    const before = globalThis.idhan;
    t.after(() => {
        globalThis.idhan = before;
    });
    const createFile = t.mock.fn();
    globalThis.idhan = {createFile};
    for (const size of [-1, 0.5, Number.MAX_SAFE_INTEGER + 1]) {
        await assert.rejects(download(size), /invalid file size/);
    }
    assert.equal(createFile.mock.callCount(), 0);
});

test('MEGA refills a two-chunk window and writes out-of-order responses in byte order', async t => {
    const before = globalThis.idhan;
    t.after(() => {
        globalThis.idhan = before;
    });
    const chunks = [];
    globalThis.idhan = {
        async createFile() {
            return {
                writable: {
                    async write(chunk) {
                        chunks.push(Buffer.from(chunk));
                    },
                    async abort() {
                    },
                }
            };
        },
    };
    const requests = [];
    let requestsBeforeFirstResponse;
    const imported = t.mock.fn();
    const run = download(fixture.bytes.length, range => {
        requests.push(range);
        const [start, end] = range.split('-').map(Number);
        const response = new Response(Uint8Array.from(fixture.bytes.slice(start, end + 1)));
        if (start === 0) return new Promise(resolve => setImmediate(() => {
            requestsBeforeFirstResponse = requests.slice();
            resolve(response);
        }));
        return response;
    }, imported);
    await run;
    assert.deepEqual(requestsBeforeFirstResponse, ['0-7', '8-15']);
    assert.deepEqual(requests, ['0-7', '8-15', '16-23', '24-26']);
    assert.equal(Buffer.concat(chunks).toString(), fixture.text);
    assert.equal(imported.mock.callCount(), 1);
});

for (const scenario of ['folder', 'multiple failures', 'single file', 'corrupt file', 'storage failure']) {
    test(`MEGA import rejection: ${scenario}`, async t => {
        const folder = structuredClone(fixture.folderResponse);
        folder.f.push({...folder.f[1], h: 'second'});
        const multiple = scenario === 'multiple failures';
        const isFolder = scenario === 'folder' || multiple;
        const url = isFolder ? `https://mega.nz/folder/example#${fixture.folderKey}`
            : `https://mega.nz/file/example#${fixture.key}`;
        t.mock.method(globalThis, 'fetch', async () => assert.fail('Unexpected global fetch'));
        const fetch = async (url, options) => {
            if (url.startsWith('https://g.api.mega.co.nz/')) {
                const command = JSON.parse(options.body)[0];
                if (command.a === 'f') return new Response(JSON.stringify([folder]));
                assert.equal(command.a, 'g');
                return new Response(JSON.stringify([{
                    at: fixture.at,
                    s: fixture.bytes.length,
                    g: 'https://download.test/file'
                }]));
            }
            // MEGA ranged download URL, for example https://download.test/file/0-26.
            const range = /^https:\/\/download\.test\/file\/(\d+)-(\d+)$/.exec(url);
            assert.ok(range);
            const bytes = new Uint8Array(fixture.bytes);
            if (scenario === 'corrupt file') bytes[0] ^= 1;
            return new Response(bytes.slice(Number(range[1]), Number(range[2]) + 1));
        };
        const imports = new Map();
        const operations = [];
        const stored = [];
        const failures = [];
        const before = globalThis.idhan;
        globalThis.idhan = {
            async createFile() {
                const staged = {
                    writable: {
                        async write(chunk) {
                            operations.push('write');
                            imports.get(staged).push(Buffer.from(chunk));
                        },
                        async abort() {
                            operations.push('abort');
                            imports.delete(staged);
                        }
                    }
                };
                operations.push('open');
                imports.set(staged, []);
                return staged;
            }
        };
        t.after(() => {
            globalThis.idhan = before;
        });
        const host = {
            options: {},
            fetch,
            async delay() {
            },
            async import(file, metadata) {
                operations.push('import');
                const url = metadata.urls[0].url;
                if (multiple || failures.length === 0) {
                    const error = scenario === 'storage failure' ? 'disk full'
                        : `Downloaded file has an unrecognised MIME type: ${url}`;
                    // The native host records the failure before rejecting import.
                    failures.push({url, error});
                    throw new Error(error);
                }
                stored.push(Buffer.concat(imports.get(file)).toString());
                imports.delete(file);
                return {existing: false};
            }
        };
        const run = new Mega(host).shared({url, domain: 'https://mega.nz', params: {}}, host);
        if (scenario === 'corrupt file') {
            await assert.rejects(run, /MAC verification failed/);
            assert.deepEqual(failures, []);
            assert.ok(!operations.includes('import'));
        } else {
            if (multiple) {
                await assert.rejects(run, error => {
                    assert.ok(error instanceof AggregateError);
                    assert.deepEqual(error.errors.map(e => e.message), failures.map(f => f.error));
                    return true;
                });
            } else await assert.rejects(run, scenario === 'storage failure' ? /disk full/ : /unrecognised MIME type/);
            assert.equal(failures.length, multiple ? 2 : 1);
            if (isFolder) {
                assert.equal(new URL(failures[0].url).pathname, '/folder/example');
                assert.ok(new URL(failures[0].url).hash.endsWith('/file/child'));
            } else assert.equal(failures[0].url, url);
        }
        assert.deepEqual(stored, isFolder && !multiple ? [fixture.text] : []);
        assert.equal(operations.filter(operation => operation === 'abort').length, multiple ? 2 : 1);
        assert.equal(imports.size, 0);
    });
}
