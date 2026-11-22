import {test} from 'node:test';
import assert from 'node:assert/strict';
import {build} from 'esbuild';

const result = await build({
    entryPoints: ['premade/packages/sdk/file-import.ts'],
    bundle: true,
    format: 'esm',
    write: false
});
const {downloadFile} = await import('data:text/javascript;base64,' + Buffer.from(result.outputFiles[0].contents).toString('base64'));
const request = {url: 'https://example.com/media.bin', referer: 'https://example.com/post'};

function mockFile(t, writable) {
    const file = {writable};
    const before = globalThis.idhan;
    globalThis.idhan = {createFile: async () => file};
    t.after(() => {
        globalThis.idhan = before;
    });
    return file;
}

test('returns the staged file after the response stream finishes piping', async t => {
    const file = mockFile(t, {abort: () => assert.fail('Unexpected abort')});
    let finishPipe;
    let startPipe;
    const started = new Promise(resolve => {
        startPipe = resolve;
    });
    const pending = downloadFile(request, async options => {
        assert.equal(options, request);
        return {
            pipeTo: async writer => {
                assert.equal(writer, file.writable);
                await new Promise(resolve => {
                    finishPipe = resolve;
                    startPipe();
                });
            }
        };
    });
    let finished = false;
    pending.then(() => {
        finished = true;
    });
    await started;
    assert.equal(finished, false);
    finishPipe();
    assert.equal(await pending, file);
});

test('aborts the staged file when the transfer fails', async t => {
    let aborted = false;
    mockFile(t, {
        abort: async () => {
            aborted = true;
            throw Error('cleanup failed');
        }
    });
    await assert.rejects(downloadFile(request, async () => ({
        pipeTo: async () => {
            throw Error('transfer failed');
        }
    })), /transfer failed/);
    assert.equal(aborted, true);
});
