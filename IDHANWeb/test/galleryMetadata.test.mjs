import assert from 'node:assert/strict';
import test from 'node:test';
import {GalleryMetadata} from '../src/galleryMetadata.ts';

function response(ids) {
    return {
        records: ids.filter(id => id !== 2).map(id => ({
            id, tags: [{domain: 'a', text: 'shared'}, {domain: 'b', text: 'shared'}, {text: String(id)}],
        })),
        missing: ids.filter(id => id === 2),
    };
}

test('loads the whole result once, prioritizing viewport changes between batches', async () => {
    const ids = Array.from({length: 1200}, (_, i) => i + 1);
    const cache = new GalleryMetadata(ids);
    const requests = [];
    let visible = [1, 2];
    await cache.load({
        metadata: async batch => {
            requests.push(batch);
            visible = [2, 1199, 1200];
            return response(batch);
        }
    }, () => visible, new AbortController().signal, () => {
    });
    assert.deepEqual(requests.slice(0, 2), [[1, 2], [1199, 1200]]);
    assert.ok(requests.every(batch => batch.length <= 512));
    assert.deepEqual(requests.flat().sort((a, b) => a - b), ids);
    assert.equal(cache.counts.get('shared'), 1199);
    assert.equal(cache.missing, 1);
    assert.equal(cache.records.size, 1199);
    assert.equal(cache.pending.size, 0);
});

test('retry resumes after the last successful batch', async () => {
    const cache = new GalleryMetadata([1, 2, 3]);
    const signal = new AbortController().signal;
    await assert.rejects(cache.load({
        metadata: async ids => {
            if (ids.includes(3)) throw Error('offline');
            return response(ids);
        }
    }, () => [1], signal, () => {
    }), /offline/);
    await cache.load({
        metadata: async ids => {
            assert.deepEqual(ids, [2, 3]);
            return response(ids);
        }
    }, () => [], signal, () => {
    });
    assert.equal(cache.counts.get('shared'), 2);
});

test('discard a late response after changing searches', async () => {
    const cache = new GalleryMetadata([1, 2, 3]);
    const controller = new AbortController();
    await cache.load({
        metadata: async ids => {
            controller.abort();
            return response(ids);
        }
    }, () => [], controller.signal, () => assert.fail('published stale data'));
    assert.equal(cache.records.size, 0);
    assert.equal(cache.counts.size, 0);
});

test('keeps four batches in flight and prioritizes scrolling when a slot opens', async () => {
    const ids = Array.from({length: 3000}, (_, i) => i + 1);
    const cache = new GalleryMetadata(ids);
    const requests = [];
    let visible = [];
    const third = Promise.withResolvers();
    const release = Promise.withResolvers();
    const loading = cache.load({
        metadata: async batch => {
            requests.push(batch);
            if (requests.length === 3) return third.promise;
            await release.promise;
            return response(batch);
        }
    }, () => visible, new AbortController().signal, () => {
    });

    assert.deepEqual(requests.map(batch => batch.length), [64, 512, 512, 512]);
    assert.equal(cache.pending.size, ids.length);
    visible = [1, 3000];
    third.resolve(response(requests[2]));
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(requests.length, 5);
    assert.deepEqual(requests[4], [3000]);
    assert.equal(cache.pending.size, ids.length - 512);

    release.resolve();
    await loading;
    assert.deepEqual(requests.flat().sort((a, b) => a - b), ids);
    assert.equal(cache.pending.size, 0);
});

test('failed batches cancel siblings and late responses cannot corrupt a retry', async () => {
    const cache = new GalleryMetadata([1, 2, 3]);
    const signal = new AbortController().signal;
    const late = Promise.withResolvers();
    let siblingSignal;
    await assert.rejects(cache.load({
        metadata: async (ids, requestSignal) => {
            if (ids.includes(1)) throw Error('offline');
            siblingSignal = requestSignal;
            return late.promise;
        }
    }, () => [1], signal, () => {
    }), /offline/);
    assert.ok(siblingSignal.aborted);
    await cache.load({metadata: async ids => response(ids)}, () => [], signal, () => {
    });
    late.resolve(response([2, 3]));
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(cache.counts.get('shared'), 2);
    assert.equal(cache.missing, 1);
});
