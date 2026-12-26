# How to use

From the project root, start the disposable test stack and run the tag suite.
The stack uses loopback ports 16609 and 55432. Install `tests/api/requirements.txt`
in the project virtual environment first.

```sh
docker compose -f docker-compose-test.yml up -d --build --wait
.venv/bin/python -m pytest tests/api/test_tags.py tests/api/test_tags_relationships.py -v
```

In CLion, **Tests / Tag Tests** runs the same suite after **API Environment**
starts the stack. When finished, `docker compose -f docker-compose-test.yml down`
removes the disposable containers and their temporary data.

## Tag correctness

Run the functional tag suite against the disposable stack with
`python -m pytest tests/api/test_tags.py tests/api/test_tags_relationships.py`.

The relationship tests import real files and use fresh domains. A Python graph
walk resolves aliases and evaluates parent support and sibling suppression
in dependency order from the original record mappings. The tests compare this set with the
first active-tag read after each edit. Selected cases also check stored and
display searches, direct edges, counts and autocomplete. Generated histories
use fixed seeds. Select one with `-k 'generated_edit_history and 429'`.

The suite requires immediate visibility, one display count per distinct record,
and independent retargeting of many-to-one aliases.
Concurrency cases start HTTP requests together. Scheduling determines whether
the database transactions overlap, so a passing run cannot rule out races.

## Tag benchmarks

Install `tests/api/requirements.txt` into your configured Python interpreter.
The `pytest-benchmark` plugin measures everyday tag workflows using existing
functional assertions: reads, creation, duplicate creation, exact search,
normalization, batches, concurrent creation, autocomplete, and parent/alias/sibling
creation and removal. Invalid inputs, rollback, cycle rejection, domain isolation,
and sibling suppression are covered by functional tests instead of benchmarks. Normal API test runs skip benchmarks.

In CLion, run **Tests / Tag Benchmarks**. Its before-launch step starts Compose
and waits for healthy services, just like **API Tests**.

From the command line, with the test server running:

```sh
python -m pytest tests/api/benchmarks --run-benchmarks --benchmark-autosave
python -m pytest tests/api/benchmarks --run-benchmarks --benchmark-compare
```

There is one warm-up round followed by 10 measured rounds per scenario. Use
`--api-benchmark-rounds=50` for more samples, or `-k autocomplete` to select cases.
Results show latency distributions for each workflow. Saved results live in
`.benchmarks/` and are ignored by Git. Comparisons report changes; they do not
fail tests on a timing threshold by default.

Each round receives fresh fixture data. Fixture tag/domain creation and domain
cleanup happen outside the timer. The measured workflow includes HTTP client
work, server/database time, response decoding, assertions, and multiple requests
where the functional test uses them. The concurrency scenario also includes
thread-pool startup and synchronization. OPS therefore means workflows per
second, not individual requests per second or concurrent server throughput.

Tags have no deletion API, so rounds leave unused tags until the disposable
stack is restarted. Database size and caches can affect later results. Compare
runs using the same rounds, server build, hardware, and initial dataset; restart
the entire stack before a fresh baseline. These scenarios use small datasets and
do not yet characterize performance at production scale. Compose currently
builds Debug: use a Release server for representative performance measurements.

Benchmark times are displayed in milliseconds by default. Override with
`--benchmark-time-unit=s` to display seconds.

Batch creation benchmarks cover **1, 10, 100, 1,000, and 10,000 new tags per
request**. Run only these with:

```sh
python -m pytest tests/api/benchmarks --run-benchmarks -k create_tag_batches --benchmark-autosave
```

Each round generates a fresh namespace and payload outside the timer. Only the
HTTP request (including JSON encoding and response transfer) is timed. Response
status, result count, and unique positive IDs are checked outside the timer.
The grouped table shows milliseconds per batch; divide the batch size by mean
seconds for tags/second. Batch size is also stored in benchmark result metadata.
At the default rounds this adds 122,221 tags including warm-up, so reset the
whole disposable stack before comparing fresh runs.

## API-wide coverage

Run all functional tests with `python -m pytest tests/api`. Add `--run-benchmarks`
to include performance cases, or run **Tests / API Benchmarks** in CLion to
benchmark every supported area. **Tag Benchmarks** selects the tag benchmark file.
`--api-benchmark-rounds=10` sets rounds for all benchmarks; the earlier
`--tag-benchmark-rounds` spelling remains an alias.

| Area                 | Current functional coverage                                                                                                                        |
|----------------------|----------------------------------------------------------------------------------------------------------------------------------------------------|
| System               | Health, authentication verification in the auth-disabled test stack, database stats, MIME registry, job listing/status, metadata-rescan completion |
| Contract             | OpenAPI local references, operation IDs, response declarations, required path parameters, invalid IDs and malformed JSON                           |
| Records              | Single/batch creation, duplicate hashes, hash lookup, invalid hashes, notes, URLs                                                                  |
| Files                | Unique generated PNG import, duplicate import, exact download bytes/SHA256, metadata/info, WebP thumbnails, fixture file deletion                  |
| Tags                 | Creation/normalization/batches, lookup, autocomplete, concurrency, parent/alias/sibling relationships and cycle rejection                          |
| Record tags          | Add/remove, stored versus resolved tags, inheritance/aliases, domain filtering, immediate usage counts                                             |
| Search               | GET/POST tag/domain filters, IDs/hashes, offset, negative pagination validation                                                                    |
| Record relationships | Duplicate, alternative and unrelated creation, reciprocal lookup and clearing                                                                      |
| Clusters             | Writable disposable cluster creation, listing, info, name/ratio modification, fixture removal                                                      |
| Hydrus               | Version/instance identity, services, client info, pages, popups, options                                                                           |

The tests need a disposable server: they create records and tags and register a
writable cluster beneath `/media`. Hash-only records/tags cannot be deleted via
the API and remain until a full stack restart. Fixtures clean up imported files and temporary domains.
File tests generate a tiny valid PNG with fresh pixels using Python's standard
library; no external sample assets or network downloads are needed.
The additional benchmark groups measure read endpoints, record batch creation (1/10/100/1,000 records), reads of
imported records, and GET/POST search. Request generation
and validation are outside their timers. These are small-fixture HTTP benchmarks;
large search corpora, large file transfers, and sustained concurrent load still
need dedicated datasets.

Coverage is expanding; this is not complete behavioral coverage of every route.
Still needed: auth-enabled permissions, full Hydrus compatibility, job failure
and cancellation, streamed events, embedding models/search,
thumbnail variants, maintenance workflows, and broader metadata/media formats.
The OpenAPI checks inspect the entire native contract but do not replace those
endpoint-specific tests.

## Local services only

API tests and benchmarks must target the disposable local test stack. `--api-url`
and `IDHAN_TEST_API_URL` accept only HTTP loopback origins (`127.0.0.1`, `::1`,
or `localhost`), without credentials, paths, queries, or fragments. The session
network guard also blocks non-loopback DNS, TCP connections, and UDP sends from
Python, including attempts made by clients other than the shared fixture.
The API client ignores proxy environment variables and does not follow redirects.

The Compose runtime network is `internal`, preventing the server and downloader
from accessing external services. Fixed-destination TCP relays publish only the
local API and PostgreSQL ports; the application containers have no external
network attachment. Image builds and initial image pulls may download dependencies.
URL-association tests store loopback URLs without fetching them. Future downloader tests must run local fake upstream
services
on the isolated Compose network, rather than using real websites. These controls
do not identify other applications listening on loopback: use the dedicated test
stack, not a development or production server exposed locally.

## Database-only tag checks

Run the explicit mapping checks on the disposable stack. They cover imports in
both orders, missing and restored files, deletion, partition writes and domain
cleanup. The script rolls back its rows.

```sh
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/active_tag_mappings.sql
```

Verify domain and set ownership, AGE edge updates, set assignments and
graph cleanup with the following command. It rolls back the test data.

```sh
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/tag_graphs.sql
```

Run the graph checks on a disposable database. They exercise strict merge
validation, domain boundaries, shared compilation and immediate publication.
The domain alias checks
cover synchronous chain edits, cycle changes and domain moves. The aliased
mapping checks cover duplicate support, late file imports and set isolation.
The normalized rule checks cover both endpoints, duplicate rules, mixed
cycles and restoration. The domain result checks cover transitive inheritance,
suppression flags and independent support. The set result checks cover the
visible domain boundary, cross-set chains, duplicate support, set selection
and changes to inherited tags. The projection checks cover partition
imports, shared sets, record reassignment and file removal.
The sequence checks verify that repeated tags preserve tag and
namespace IDs. All scripts roll back their rows. PostgreSQL sequences still
advance for new rows.

```sh
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/effective_tags.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/tag_preview.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/domain_aliases.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/aliased_tag_mappings.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/normalized_tag_rules.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/domain_tag_mappings.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/set_tag_mappings.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/tag_projections.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/tag_sequences.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/bigint_ids.sql
```

## Two-stage validation

Check that downstream changes never write to the alias cache or update
mapping ideals, even when a statement would affect zero rows. The alias
refresh test also rejects whole-record evaluation for incremental edits.
The shared refresh test checks alias chains, independent parent support and
mixed updates. The trigger guards fail if unchanged inputs cause nested writes.

```sh
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/incremental_rules.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/alias_refresh.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/shared_refresh.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/mapping_refresh.sql
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/trigger_guards.sql
```

Generate three reproducible edit histories and compare the incremental SQL
logic with a Python topological evaluator after each edit. The fixture rolls
back its writes.

```sh
.venv/bin/python tests/api/tag_history.py | docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test
```

Run the acceptance workload only against a local PTR clone with the matching
domain and tag IDs. Supply IDHAN_TEST_API_KEY when authentication is enabled.

```sh
PYTHONPATH=tests/api .venv/bin/python tests/api/benchmarks/relationship_search.py --url http://127.0.0.1:16609
```

The test checks 30 complete responses per case after a warm-up and reports
nearest-rank p95 including HTTP transfer. The separate query timing is the
server-reported median. A 500 ms p95 or higher fails the check.

## Historical single-stage alias benchmark

This older experiment merges the direct source edges in one pass and cannot
serve as a correctness oracle for the two-stage pipeline.

Run these commands in one fresh psql session from the repository root.
Use record IDs from the database being tested.

```sql
SET search_path = idhan, public, ag_catalog;
\i tests/api/benchmarks/active_aliases.sql
SELECT * FROM pg_temp.benchmark_resolve_tags(ARRAY[1, 2]) ORDER BY 1, 2, 3;
```

The SQL baseline snapshots canonical rules in temporary tables. It resolves
current mappings for the requested records, deduplicates within each domain,
adds parents, and applies transitive sibling suppression. Start a new session
after editing rules. Run `tests/api/benchmarks/test_active_aliases.sql` with
psql in a separate session for a self-contained fixture.

For timing, run `psql -X -f tests/api/benchmarks/time_active_aliases.sql` in
a fresh connection to the test database. The script samples up to 1,000
stored files in deterministic order across all domains. It reports setup
separately, warms each batch once, then measures five database-side calls
that count the resolved rows. Throughput includes untagged files. The script
rolls back its temporary objects. These timings exclude API and network costs.

## Apache AGE

After server startup, verify that a second PostgreSQL session can query a
relationship created by the first session without manually loading AGE.

```sh
docker compose -f docker-compose-test.yml exec -T postgres psql -X -U idhan -d idhan-test < tests/api/age.sql
```
