# IDHAN JS APIs

## Implemented list

- [URL](https://developer.mozilla.org/en-US/docs/Web/API/URL_API)
- [Fetch](https://developer.mozilla.org/en-US/docs/Web/API/Fetch_API)
- [File](https://developer.mozilla.org/en-US/docs/Web/API/File)
- [Headers](https://developer.mozilla.org/en-US/docs/Web/API/Headers)
- [Cache](https://developer.mozilla.org/en-US/docs/Web/API/Cache)

# Changes/Additions/Custom

## URL Additions

URL classes are given extra methods to allow parsers to check url statuses
> Note that because these are all from the database they are all async

```js
let url = new URL("https://example.com/file.jpg");

console.log(await url.type);
console.log(await url.seen);
console.log(await url.imported);
```

`URL.type` returns an string of the type of url that IDHAN recognizes it as.

- `direct` The URL provides a direct file `https://example.com/file.jpg`
- `post` The URL provides a post (metadata + one or more direct urls)
- `unknown` URL has no given type. Or has never been seen before

`URL.seen` returns a boolean that indicates if the URL has ever been seen by IDHAN before.

`URL.imported` Returns true if the url is direct and the file is **confirmed** in at least one storage medium