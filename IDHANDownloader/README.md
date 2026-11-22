# Downloader code map

## QuickJS feature runner

`IDHANQuickJSTester` runs a JavaScript file directly with the current native
`Headers`, `URL`, and `URLSearchParams` bindings. It requires no parser class,
manifest, registry, server, or database. Enable `BUILD_IDHAN_QUICKJS_TESTER`
(on by default), then build and run:

```sh
cmake --build build/debug --target IDHANQuickJSTester
build/debug/bin/IDHANQuickJSTester scratch.js hello
build/debug/bin/IDHANQuickJSTester --module scratch.js
```

For example, `scratch.js` can contain:

```js
const url = new URL("https://example.com/?feature=quickjs");
console.log(url.searchParams.get("feature"), scriptArgs[0]);
Promise.resolve().then(() => print("Promise jobs run too"));
```

Trailing arguments are available in `scriptArgs` (excluding the script filename).
`print()` and `console.log/info/debug()` write to stdout; `console.warn/error()`
write to stderr. Values use JavaScript string conversion. Each line goes through
spdlog with a timestamp, level and thread prefix, and is flushed immediately.

Files run as global scripts unless `--module` is supplied or their name ends in
`.mjs`. Modules support exports and top-level `await` on promises resolved by
the QuickJS job queue. The runner waits until every pending native call has
settled and reports exceptions, unhandled promise rejections, and unfinished
module initialization with a nonzero exit status. It provides no module loader,
network APIs, or QuickJS `std`/`os` modules.

`--runs <count>` evaluates the file as a module and then calls its default
export `count` times, passing the run index, before waiting for all of them.
The runner also installs `sleepRandom()`, a native coroutine that sleeps for
0 to 10 seconds and resolves with the number of seconds slept, so concurrent
runs can be observed resuming in completion order:

```sh
build/debug/bin/IDHANQuickJSTester --runs 5 quickjs-tester/test.js
```

## Reflected global methods

Include `idhan/downloader/bindings/reflect/install.hpp`, annotate
free functions, and install their namespace into a runtime:

```cpp
namespace example
{

[[= idhan::js::globalMethod( "greet" )]]
std::string greet( std::string name, std::optional< std::string > suffix )
{
    return "Hello, " + name + suffix.value_or( "!" );
}

void install( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
    idhan::js::installGlobalMethods< ^^example >( runtime );
}

}
```

JavaScript can then call `greet("world")`. Only annotated functions declared
directly in that namespace are exposed. Conversion, required argument counts,
trailing optional arguments, and exception handling use the same dispatcher as
reflected class methods.

Functions and methods may return `idhan::runtime::Task<T>`. The call returns a
promise immediately; the task runs on the runtime's work executor and the
promise settles on its js executor, so the runtime must be created with
`JSExecutors`. Coroutine bindings must take their parameters by value, and a
method's receiver stays alive until its promise settles.

The same header provides `installClassBindings<T>(runtime)` to register a native
class, install its annotated members on its prototype or constructor, and expose
its constructor globally. Mark each public C++ constructor that JavaScript
can call with `[[= idhan::js::Constructor {}]]`. By default, classes without an
annotated constructor can only be instantiated by the host. The installer also
accepts a custom constructor callback and JavaScript constructor arity as its
second and third arguments.

## Library layout

Public C++ interfaces live in `include/IDHANDownloader/`. Implementation files
live in `src/`. Start with `DownloaderContext.hpp` to create the downloader,
`DownloaderConfig.hpp` for settings, and `DownloaderHost.hpp` for the services
provided by the embedding application (the server or standalone tester).

| System             | Public headers | Implementation | Responsibility                                                               |
|--------------------|----------------|----------------|------------------------------------------------------------------------------|
| Sessions           | `session/`     | `session/`     | Crawl lifetime, queued work, progress, events, and parser scheduling         |
| Imports            | `imports/`     | `imports/`     | Hand files and their metadata to the embedding application's import backend  |
| HTTP               | `http/`        | `http/`        | Transfers, host lanes, rate limits, bandwidth, and request timing            |
| Cookies            | `cookies/`     | `cookies/`     | Cookie storage, request cookies, and persistence hooks                       |
| Parsers            | `parsers/`     | `scripts/`     | Parser discovery, registration, URL classes, updates, and bytecode caching   |
| Secrets            | `secrets/`     | `secrets/`     | Credential lookup and domain scoping                                         |
| URLs               | `urls/`        | `urls/`        | URL comparison and URL utilities                                             |
| JavaScript runtime | —              | `js/`          | Execute parser scripts with QuickJS; expose host APIs through `js/bindings/` |

Parser source code and the TypeScript SDK live in `premade/`. The standalone
command-line host lives in `tester/`. The server's database and file-storage
implementations of the host interfaces live in `IDHANServer/src/downloader/`.

## Import flow

`const handle = session.queueImport(options)` queues a file immediately without
creating a promise or retaining the parser. Ignore the handle for fire-and-forget
imports, or use `await handle.importFinished` to wait for persistence and receive
`{existing}`. The promise is created on the first `importFinished` access; subsequent reads
return the same promise. A handle can report completion even after the import has
finished, while its download session is still available. It is not transferable
to another session.

The handle and queued request share a native completion record without JavaScript
references. The session reports completion and failures through session events even
when no status is requested. Queued imports still consume native queue memory until
processed. The native `idhan` host exposes the same `queueImport()` method.

The structs in `imports/ImportSink.hpp` describe the boundary between the
downloader and its import backend. They are separate from the parser's JavaScript
arguments and HTTP request options.

1. The parser calls `idhan.queueImport(options)` with a direct file URL.
2. Unless forced, the session checks `ImportSinkFactory::findStoredRecord()`
   for a locally stored file matching the direct URL. The check returns an optional
   record ID and does not apply metadata or complete the import.
3. `ImportSinkFactory::open()` creates a sink. The request's `stored_record` holds
   the matching record ID, if any.
4. When no stored record is available, HTTP transfers deliver file chunks through
   `ImportSink::write()`.
5. Both cases call `finish(ImportMetadata)`. The backend uses the stored record
   or imports the downloaded bytes, then applies tags, URLs, and session links in
   the same completion step. Downloads also supply the byte count, content type,
   filename, and final URL after redirects.
6. The backend returns `ImportResult`: the record ID, whether it already existed,
   and a human-readable note. The parser's promise currently resolves without
   exposing that result, or rejects on failure.

Forced imports skip the stored-file check. The parser is responsible for supplying
an import URL that identifies a file, regardless of the HTTP method or request body.
With `importDirect()`, the parser supplies bytes through a writer instead of an HTTP
transfer; finishing the writer still finalizes the backend sink. Its associated
page URLs are not classified as direct file URLs.

## HTTP rate limits

Each host (or configured lane group) has one request-start budget shared by all
sessions and parser instances. API post and tag requests to the same host consume
the same budget. Refreshing host settings preserves recent starts and server
backoff. A 429 pauses that shared lane before the transport releases its slot,
without waiting for cookies or completion workers. Already-started requests may
still finish during the pause.

## Follow routing

`follow()` checks the destination URL against the registered parser routes,
including learned hosts. Matching pages run their destination parser; unclaimed
HTTP(S) URLs go directly to file download and import, even on another domain.
Follow tags reach either path, and repeated URLs are still deduplicated. Known
page URLs without a handler remain skipped. Submitted root URLs can still run
discovery hooks before falling back to file download.

The selected route travels with queued work, so a followed file is not sent back
through discovery when execution begins.
