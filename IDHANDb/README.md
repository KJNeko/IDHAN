# IDHANDb

IDHANDb provides coroutine PostgreSQL access through libpq and Folly. Public
headers live under `include/idhan/db/`; `include/IDHANDB.hpp` declares `DBTask`.

## Context and queries

Initialize Folly at process startup. Construct a `DBContext` with `DBConfig` and
an application executor keep-alive token, then await `start()`. The context owns
its reactor and connection pool; keep the application executor alive until work
has drained. The process supports one `DBContext` instance.

Bind runtime values with `DBBindings`, including typed arrays. Codecs encode
PostgreSQL wire values and decode result columns into domain types:

```cpp
idhan::db::DBBindings bindings;
bindings.bind(std::int64_t { 42 });
auto rows = co_await db.query("SELECT $1::bigint", std::move(bindings))
    .rows<std::int64_t>();
```

`query()` returns a lazy `DBTask`. Await `.rows<T...>()` for typed rows, `.result()`
when no typed rows are needed. Query
errors throw `DBQueryError`; decoding errors retain query and column context.

Use `co_await db.transaction()` for a transaction lease. Queries on that lease
share a transaction connection; explicitly await `commit()` or `rollback()`.
Callers control transaction policy. Await `DBContext::drain()` during shutdown.

`DBConfig` controls normal and transaction connection counts, reactor threads,
statement timeout, and slow-query logging. Queries use `PQsendQueryParams`.
The public fields `prepare`, `request_id`, and `log_secrets` are currently unused. `DBBindings.hpp`, `DBResult.hpp`, and
their `detail/` headers define codecs and typed row access.

## Shutdown and failures

Finish transactions before awaiting `DBContext::drain()`. Shutdown stops accepting
new work, waits for queued operations, and closes PostgreSQL sessions. A query
created on a transaction must start before commit or rollback begins.

A transport failure fails pending operations on that connection. The pool skips
failed connections and does not reconnect or retry statements automatically.

## Build

With `BUILD_IDHAN_SERVER` enabled, build the library using
`cmake --build build/debug --target IDHANDb`. For server integration tests,
see [the API test guide](../tests/api/README.md).
