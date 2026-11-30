# IDHAN Agent Guide

IDHAN is a C++26 media-archival server with a booru-style tagging model and
Hydrus Network compatibility, built on CMake, PostgreSQL, Proxygen/Folly, and Qt6.

## Role

Agents inspect and review by default: read code, search, and use read-only Git
commands, then report findings with file and line references. Edit files, build,
run tests, or change Git state, databases, or other persistent state only when
the user explicitly asks, and only within the scope they named.

## Layout

- `IDHAN/`: shared types and utilities. `IDHANServer/`: HTTP server, API handlers,
  jobs, filesystem clusters. `IDHANDb/`: coroutine PostgreSQL access.
  `IDHANHttp/`: transport, routing, validation. `IDHANDownloader/`: downloader
  runtime and JS parsers. `IDHANModules/`: module interfaces and runners.
  `IDHANMigration/`: schema migrations. `IDHANClient/`: Qt6 client library.
  `tools/HydrusImporter/`: Qt importer. `tests/` and `IDHANDownloader/tests/`:
  Catch2 suites.
- `dependencies/` and `3rd-party/` are vendored and read-only.
- Hydrus constants are generated at build time from `3rd-party/hydrus/` into
  `<build>/IDHAN/generated/hydrus/*_gen.hpp` by
  `IDHAN/cmake_modules/GenerateHydrusConstants.cmake`; change the generator,
  never the output. Any `IDHAN/include/hydrus/*_gen.hpp` files are gitignored
  leftovers from older builds.

## C++ conventions

- Write C++ that a new C++ developer can follow. Use direct operations and
  familiar control flow. Use `clear()` to discard a vector's contents. With
  the default allocator, swap with an empty vector when its storage must
  also be released. `shrink_to_fit()` is a non-binding request. Optimize
  only when there is a demonstrated need.
- Coroutine APIs use unsuffixed names; synchronous counterparts take `Sync`.
  Use `Async` only where an external API requires it or the distinction has a
  concrete benefit.
- File-local helpers are `static` or live in a named project namespace.
- Use library types directly; a wrapper must add ownership or behavior.
- Return owned values: `std::optional<T>` for absence, `std::expected<T, E>`
  for failure details, a struct for multiple results.
- Name `std::expected` results with an `_e` suffix. After checking `has_value()`,
  bind a named reference to `.value()`. When `E` is move-only, use `*` instead,
  since `.value()` requires a copyable `E`.
- One class per header, unless a second class is used only by the first.
- Use the ID aliases in `IDHAN/include/IDHANTypes.hpp` and `SHA256` for hashes.
- Lazy `runtime::Task` lambdas collected by Folly are captureless and take
  explicit parameters. Move long callback bodies into named functions.
- Declare locals at first use. Write the declaration and the `if` as separate
  statements, and split compound conditions into sequential guard clauses.
- Leave one blank line after every `if` body, and two after an early-return
  guard that is followed by another guard.
- Write code without comments. The one required comment sits beside each regular
  expression and shows a value it matches (a concrete URL for URL patterns).
  Leave existing comments in place, correcting or deleting one only when your
  change makes it inaccurate.

## HTTP and coroutines

- I/O on primary paths is asynchronous and awaited. Synchronous I/O belongs only
  in an explicit fallback; running a blocking call in a coroutine or on another
  thread is still synchronous.
- Native routes are handler declarations in `idhan::httpapi` headers under
  `IDHANServer/src/httpapi/`, annotated with `[[= http::Endpoint{method, path}]]`
  and discovered at build time into `gen_routes.hpp`. Handlers return
  `http::HTTPTask< http::JsonResult<T> >` (or `http::JsonResponse<T>`). Every
  native route requires an API key; mark open endpoints `[[= http::Public {}]]`.
  Success defaults to JSON with status 200; `[[= http::Output<
  http::ErrorResponse >{status}]]` documents extra error responses. Errors use
  `http::Response::error(status, message)`. Hand-built `http::RouteDefinition`s
  are only for the Hydrus API (`hydrus.cpp`) and the OpenAPI route.
- Parse bodies with reflected `http::JsonBody<T>` structs, or
  `readValidatedJsonBody` for dynamic input. Use simdjson directly only for
  dynamic parsing, checking types and error codes first. In remaining JsonCpp
  code, check types before `as*()`.
- `runtime::Task<T>` and `http::HTTPTask<T>` alias `folly::coro::Task<T>`. Await
  Folly tasks from a Folly task or through `folly::coro::co_withExecutor`.
  `IDHANTask` has no executor: a Folly task may await it, never the reverse.

## Database and storage

- Schema changes are new migrations in
  `IDHANMigration/src/<type>_<object>/NNN-description.sql`: one object per file,
  globally unique sequential numbers. Add a new highest-numbered migration
  instead of editing an existing one.
- Queries go through typed domain helpers (`IDHANDb/include/idhan/db/DBContext.hpp`,
  decoded with `.rows<T...>()` or `.result()`). Search for an existing helper
  first. Inline SQL is for one-off reports, aggregates, and dynamic search.
- PostgreSQL triggers and views resolve tag aliases, siblings, and parents;
  application code reads the resolved results.
- Pass runtime parameters, including arrays, through `db::DBBindings`.
- Locate stored files with `filesystem::findRecordFilePath` or
  `findPresentRecordFilePath` (`IDHANServer/src/filesystem/recordFilePath.hpp`),
  and write them through `filesystem::ClusterManager::beginWrite`.

## Modules

- Modules run in separate `IDHANModuleRunner` processes; the server calls them
  through `RemoteModule` proxies (`IDHANServer/src/modules/`), and module file I/O
  stays behind `ModuleFile`/`ModuleSink`.

## Configuration

- Precedence: CLI flags, `IDHAN_{GROUP}_{NAME}` environment variables, then
  config files (see `IDHANServer/src/Config.hpp`). Default port 16609.
