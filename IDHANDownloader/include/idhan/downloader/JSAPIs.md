# IDHAN JS APIs

## Implemented list

- [URL](https://developer.mozilla.org/en-US/docs/Web/API/URL_API)
- [Fetch](https://developer.mozilla.org/en-US/docs/Web/API/Fetch_API)
- [File](https://developer.mozilla.org/en-US/docs/Web/API/File)
- [Headers](https://developer.mozilla.org/en-US/docs/Web/API/Headers)
- [Cache](https://developer.mozilla.org/en-US/docs/Web/API/Cache)

# Changes/Additions/Custom

## Disk-backed files

The native host can give a parser a `File` backed by an open file descriptor.
The host keeps the file contents stable while the parser uses it.
Scripts cannot construct a `File` or `Blob` or open a filesystem path. A
`File` exposes `name`, `lastModified` (Unix time in milliseconds), `type`,
and `size` (bytes).

`stream()` reads bounded chunks through the runtime I/O backend, using
io_uring on Linux when available. Each call starts a fresh stream.
`slice(start, end, type)` returns a `Blob` view of
the same descriptor and reads only that range. `arrayBuffer()` and `text()`
load the entire file or slice into memory.

## Fetch response bodies

`fetch()` resolves when the response headers arrive. Read `response.body` as a
forward-only stream of `Uint8Array` chunks. Each read takes all currently queued
bytes. libcurl pauses receiving when its next chunk would exceed the per-response
queue limit, which defaults to 32 KiB.

```js
const response = await fetch(url);
for await (const bytes of response.body) {
    await writer.write(bytes);
}
```

`response.arrayBuffer()`, `response.text()`, and `response.json()` consume the
whole body into memory.

## URL Additions

```js
let url = new URL("https://example.com/file.jpg");
let url_state = await idhan.fetchUrlState(url);

console.log(url_state.type);
console.log(url_state.seen);
console.log(url_state.imported);
```

`state.type` returns an string of the type of url that IDHAN recognizes it as.

- `direct` The URL provides a direct file `https://example.com/file.jpg`
- `post` The URL provides a post (metadata + one or more direct urls)
- `unknown` URL has no given type. Or has never been seen before

`state.seen` returns a boolean that indicates if the URL has ever been seen by IDHAN before.

`state.imported` Returns true if the url is direct and the file is **confirmed** in at least one storage medium
