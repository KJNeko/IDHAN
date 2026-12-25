# IDHAN TypeScript client

`@idhan/client` is an ESM package for apps that talk to the IDHAN server. It uses the runtime's built-in `fetch`.

From `libs/ts`, install the development dependency and build the JavaScript and type declarations.

```sh
npm install
npm run build
```

Install the folder into another app with `npm install /path/to/IDHAN/libs/ts`.

## Connect

```ts
import {IDHANLibrary, IDHANApiError} from '@idhan/client';

const client = new IDHANLibrary({host: 'https://archive.example', api_key: userKey});
await client.verifyAuthentication();
```

Use `IDHANLibrary` for HTTP access. `IDHANClient` includes the same methods and opens a WebSocket for
subscriptions, download sessions, logs and worker stats. Call `client.close()` when disposing of that client.

The SDK sends the key in the Authorization header, including for media. Supply a user key at runtime.
HTTP failures throw `IDHANApiError` with a numeric `status` and the server's error message when available.
Handle cancellation and network failures separately from HTTP errors.

## IDs and numeric precision

The exported [ID types](src/ids.ts) follow the [server definitions](../../IDHAN/include/IDHANTypes.hpp).
Use `number` for record, archive, tag, namespace, note and tag domain IDs. The server uses signed 64-bit
record and tag IDs. The SDK supports IDs from 1 through `Number.MAX_SAFE_INTEGER` (9,007,199,254,740,991).
`JobID` is an unsigned 64-bit value represented by `bigint`.

| SDK value                                                                     | Type             |
|-------------------------------------------------------------------------------|------------------|
| File size in bytes, archive file count, tag usage counts, daily import totals | `bigint`         |
| Search timing, debug row counts and step timings                              | `bigint`         |
| Page count, offsets, dimensions, durations and import timestamps in seconds   | `number`         |
| File creation and modification times                                          | `Date`           |
| Event sequence, log thread ID and log time in microseconds                    | Decimal `string` |

Use bigint literals for arithmetic, for example `(info.file?.sizeBytes ?? 0n) / 1024n`.
For JSON storage, explicitly encode bigint values as decimal strings.

```ts
const json = JSON.stringify(info, (_, value) => typeof value === 'bigint' ? value.toString() : value);
```

## Database maintenance

Call `await client.jobApi.vacuumDatabase()` to queue a manual `VACUUM (ANALYZE)` for the
IDHAN schema. The returned job ID identifies the entry in `await client.jobApi.list()`.
An active vacuum job on the same server causes a second request to return HTTP 409.

## Gallery

```ts
async function loadPage(tags: string[], offset: number, signal: AbortSignal) {
    const ids = await client.search({
        tags, offset, limit: 60, sort: {by: 'import_time', order: 'desc'}
    }, signal);
    const {records} = await client.metadata(ids, signal);
    return {records, nextOffset: ids.length === 60 ? offset + ids.length : undefined};
}

const controller = new AbortController();
const firstPage = await loadPage([], 0, controller.signal);
```

Call `controller.abort()` when leaving the screen or replacing a search. Use a new controller for the next search.
An empty tag list browses active records. Supply either `tags` or `tag_ids`. Use `tag_domains` to restrict the
search. Both `GET /search` and `POST /search` return an ordered JSON array of record IDs.
Send filters in the POST body. The server rejects response selection flags, the legacy `return` field and `debug`.
Use the array length for pagination. A full page may be followed by an empty one.
Advance by the number of search hits even if some IDs went missing before metadata loaded.

`metadata(ids, signal)` automatically sends up to 1,000 IDs per request and merges the responses.
Both `records` and `missing` preserve their relative input order and duplicates. Empty input makes no request.
For progressive rendering, use the same batching logic directly.

```ts
for await (const {records, missing} of client.metadataBatches(ids, controller.signal)) {
    appendToGallery(records, missing);
}
```

Only one batch is in flight at a time. Breaking the loop skips later requests. A failed request stops
iteration and rejects the combined call if using `metadata()`.

## Media and details

```ts
const record = client.record(42);
const [info, notes] = await Promise.all([record.info(), record.notes()]);
const thumbnail = await record.thumbnail({size: 256});
const preview = URL.createObjectURL(thumbnail);
image.src = preview;
// When the image is replaced or unmounted, call URL.revokeObjectURL(preview).
```

Load thumbnails for visible cells. Sizes range from 1 to 4096 pixels. On mobile, use the runtime's Blob
or file APIs. For originals, `await record.file({download: true})` returns a Fetch Response so you can
read its stream where supported, or call `.blob()`. The download option sets the server disposition.
The app controls saving the response.

`info()`, `scanMetadata()`, `metadata()` and `metadataBatches()` all use the same grouped `RecordInfo`.
Use `info.id`, `info.sha256`, `info.archiveIds`, `info.tags` and `info.urls` directly.
The handle's `record.id` is also available before a request completes.

| Optional group | Available fields                                                             |
|----------------|------------------------------------------------------------------------------|
| `info.file`    | `sizeBytes`, `mimeType`, `extension`, `createdAt`, `modifiedAt` and `parsed` |
| `info.media`   | Fields for an image, image project, video, audio track or animation          |
| `info.archive` | `id`, `encrypted` and `fileCount` when the record itself is an archive       |

```ts
const {file, media} = info;
console.log(file?.mimeType, file?.sizeBytes, file?.modifiedAt?.toISOString());
if (media && 'width' in media) console.log(media.width, media.height);
if (media?.type === 'video') console.log(media.frameRate, media.hasAudio);
if (media?.type === 'audio') console.log(media.sampleRate, media.channels);
```

File timestamps are JavaScript `Date` objects with millisecond precision. The SDK omits `media` when
the type is unknown or its required fields are incomplete. Other record details remain available.
`scanMetadata()` requests a rescan and returns updated info.

Use `annotations()` for text boxes over an image, such as translations. Coordinates are pixels of the
original file. The text may contain the source site's HTML, so sanitize it or show it as plain text.

Use `relationships()` for alternatives and duplicates, or `similar({distance: 8, limit: 40})` for matches.
Similarity results are capped at 1,024 and autocomplete at 256. These endpoints have no offset.

## Editing

```ts
const domains = await client.tagDomains();
const domain = domains[0]; // In an editor, use the selected domain.
if (domain) {
    const matches = await client.autocomplete('land', {tag_domains: [domain.tag_domain_id]});
    const selected = matches[0];
    if (selected) await record.addTags(domain.tag_domain_id, [selected.tag_id]);
}
const updatedNotes = await record.addNote('Reviewed');
await record.addUrls(['https://example.org/source']);
```

- `tags()` lists stored IDs by domain. Use these IDs for `removeTags(domainId, ids)`.
  `activeTags()` includes resolved tags. `tagProvenance()` explains aliases and inheritance.
  `client.tagInfo(id)` resolves a tag's text and usage counts.
- `client.addTags(domainId, ids, {tags: ['landscape']})` applies shared tags. For individual sets use
  `{sets: [['sky'], ['sea']]}` with two records. `client.removeTags(domainId, ids, sets)` takes one
  array of numeric tag IDs per record.
- `addNote(text)` and `removeNote(noteId)` return the updated list. Refresh `urls()` after
  `addUrls(urls)` or `removeUrls(urls)`. Record handles do not cache responses.

## Imports and lookup

```ts
const result = await client.importFile(file, {filename: file.name});
if (result.status === 4) {
    console.warn(result.reason);
} else if (result.status === 3) {
    console.log('Previously deleted', result.record_id);
} else {
    console.log(result.status === 1 ? 'Imported' : 'Already present', result.record_id);
}
```

Pass a browser File, Blob or ArrayBuffer. Use `force_import: true` only for an intentional reimport.
`record.deleteFile()` deletes the stored file and returns `{deleted}`.

- `findRecord(sha256)` returns a handle or undefined. `randomRecord()` returns a handle or throws HTTP 404
  when no active records exist.
- `createRecord(sha256)` returns a handle and `createRecords(hashes)` returns IDs in input order.
  These register hashes without uploading media.
- `setImportTimes([{sha256, import_time}])` backdates imports using Unix seconds. The SDK keeps the earliest
  timestamp per hash, splits requests at 10,000 entries and totals the updated count. If a later request
  fails or is cancelled, earlier updates remain committed. Retrying the same timestamps is safe.
- `importHistory({from, to})` lists daily statistics using the local UTC offset by default.
  `total_size` is the end-of-day stored byte count after deletions, including activity before `from`. Older servers omit
  it.

## Subscriptions and native media

Use `client.subscriptionApi` on either client for snapshots and commands. The event client also
exposes `client.subscriptions` for live state. For example, `schedule(signal)` omits record IDs,
`newestGroupRecords(5, signal)` returns preview IDs per group, and `records(id, {limit: 5}, signal)`
returns one subscription's newest IDs. Use `recommendations`, `setRecommendationDisabled`, `add`,
`updateGroup` and `run` for recommendations and scheduling changes.

For native loaders, `record.thumbnailSource(size)` and `record.fileSource()` provide a URI and
authentication headers. Keep these credentials private. The file source points to the original.
Record sheets can display `info.parserFields` and `info.otherFields` as label and value pairs.

## Maintaining the record model

Keep server field names, timestamp units, parser conventions and request limits in the
[metadata adapter](src/internal/recordMetadata.ts). The SDK uses it for both single and batch requests.
Define the [public types](src/RecordInfo.ts) independently. When the server changes a field, update the
adapter to preserve the existing application contract. Expose new fields when they have a clear use in
the app. Parser-specific JSON stays internal.

### Moving a field between endpoints

Register a replacement for the affected operation in `src/internal/recordMetadata.ts`. For example,
if a future API 1.2.0 moves URLs out of the info response, the read adapter could use both endpoints.

```ts
async function readInfoWithUrls(http: Http, id: number, signal?: AbortSignal): Promise<RecordInfo> {
	const [info, urls] = await Promise.all([
		http.json<Omit<RecordResponse, 'urls'>>(`/records/${id}/info`, {signal}, integerFields),
		http.json<string[]>(`/records/${id}/urls`, {signal})
	]);
	return recordInfo({...info, urls});
}

const infoSource = versioned(readInfo, {since: [1, 2, 0], use: readInfoWithUrls});
```

This example is hypothetical. Register scan and batch changes independently when those contracts change.
Keep batch reads batched where the server supports them. A batch iteration selects its source once.

The SDK chooses the newest applicable implementation using the numeric `idhan_api_version` from
`/version`. Operations with only a baseline skip discovery. Concurrent lookups share one request per
client. A failed initial lookup rejects the operation and can be retried. Call `client.version()` after
a server upgrade to refresh the cached API version.

## Record checklist

Based on the [OpenAPI document](../../openapi.json) and the server handlers.

- [x] Authenticate, search, look up hashes and pick random records.
- [x] Read metadata in batches, rescan, display thumbnails and fetch originals.
- [x] Inspect stored and active tags, autocomplete tags and edit individually or in bulk.
- [x] Read and edit notes and URLs.
- [x] Read image annotations.
- [x] Create records, import files, backdate imports, view history and delete files.
- [x] Read relationships and similar records.
- [ ] Edit relationships and review undecided duplicates.
- [ ] Verify SDK behavior with mocked HTTP responses and a live test server.

## Live stream lifecycle

Use HTTP for browsing, history, configuration and other occasional reads. Use the event stream for
live changes. Desktop and high-volume clients can keep their chosen watches running indefinitely.

Call `client.event_stream.pause()` to stop the socket and automatic retries without disposing of
the HTTP client. Store watches and log levels can still change while paused. Offline watch calls
record local intent and return before server acknowledgement. Raw sends require an authenticated
socket. Call `client.event_stream.resume()` to authenticate a fresh session and rebuild current
watches. Cached state may be stale until snapshots arrive. Transient events during a deliberate
pause are skipped. Refresh any needed history over HTTP. `ready` resolves on first authentication
only. Listen for subsequent `auth` events when tracking reconnections. `client.close()` is final.

Unexpected disconnects retry with jitter and exponential backoff up to 30 seconds. If watches are
unchanged and acknowledged, the client requests replay from its last processed sequence. A new
session or server resync rebuilds watches. Replay is bounded and does not guarantee durable delivery.

## Live subscription runs

Both live feeds use the subscription's numeric `session_id`. Wait for a session ID before
watching. Passing no scope to a raw subscribe requests every session.

- `await client.sessions.watchProgress(sessionId, true, holder)` requests `subscription_progress`.
  Read `client.sessions.sessions[sessionId]?.progress` on store changes. An active run sends
  an initial snapshot and subsequent totals. The generator's item ID identifies the run.
  `done` counts terminal items including failures, cancellations and skips. `total` includes
  the generator and grows as it discovers work. Use subscription state for completion.
  Release with the same holder and `false`.
- `client.sessions.followRecords(subscriptionId, sessionId, {limit, onRecords, onError})`
  returns a cleanup function. It watches `subscription_records_added`, then reads the initial
  HTTP page and merges links that arrived during the read. The live event has no historical
  snapshot. Each committed link can point to a pre-existing library record. New links appear
  first, including older IDs. Omit the limit for a full file list. Fresh sessions and resyncs
  reload the page. Use `subscriptionApi.records` for authoritative post order after completion.
- `subscriptionApi.newestGroupRecords(count)` requests up to `count` highest IDs per
  subscription via HTTP `record_limit`. The full count remains available. Omit the parameter
  on the groups endpoint for all IDs.

Only request item events when displaying individual jobs. They include historical data.
