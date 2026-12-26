# Database migrations

[0001](../migrations/0001) installs the schema through the former migration 734.
Each component keeps its tables, functions, indexes, seed rows and constraints
together. Files run in filename order, so use zero-padded prefixes.

## Optional maintenance before startup

Start `IDHANServer` with `--db-maintenance-before-launch` to run `VACUUM (VERBOSE, ANALYZE)`
after database initialization and before migrations. This runs on every launch with the flag,
even when no migrations are pending. Omit it for normal startup.

PostgreSQL processes all tables the connecting role can maintain across the configured database,
including other schemas. Regular vacuum makes space available for reuse within each table,
so the file size may stay the same even when PostgreSQL removes many dead rows.
If the command fails, startup stops before migrations begin.

The startup log streams PostgreSQL's per-table vacuum and sampling details. After maintenance,
it reports estimated rows and the size change for each physical table, including indexes and
TOAST storage. The summary compares tables present in both snapshots and includes elapsed time.
Concurrent writes can affect the size comparison.

## Upgrading from idhan_info

Stop the old server and back up the database before switching versions.
For a database below migration 734, first let the pre-squash server finish
its migrations. Select the schema containing `idhan_info` as the application
schema. Startup will not move tables from `public` into another schema.

On first startup the runner checks the final migration 734 marker and a few
key tables. It records the embedded checksum for `0001` without running its
SQL, renames `idhan_info` to `idhan_info_legacy`, and applies pending migrations.
These changes commit together. Application rows and sequence positions stay
in place. This check does not detect arbitrary manual schema changes.

Startup stops if both history tables are active or the legacy version is
unsupported. Resolve the conflicting history before retrying. After conversion,
use the new server. The old runner expects the original history table.

## Development

Add changes under [migrations](../migrations) using the next release number
and a four-digit step. The first change after `0001` is `0002.0001.sql`, then
`0002.0002.sql`. Use a directory such as `0002.0003/` for a multipart change.
End statements with semicolons and omit transaction control. Use unqualified
names so the configured search path selects the application schema.

The build embeds the original SQL and a SHA-256 checksum of its tokens. Formatting
between tokens and SQL comments are ignored, including inside dollar-quoted
`AS` and `DO` bodies. Quoted identifiers, string values and token boundaries
remain significant. Keep applied migrations unchanged except for formatting.
Databases that still store whole-file checksums need a one-time manual update
before startup. Back up the migration history and verify the applied SQL matches
the current migration tokens. Update only verified rows in `schema_migrations`
in one transaction, matching both the version and the old checksum. If the SQL
differs, investigate the mismatch before changing the history.

At startup the server locks the schema for migration, verifies that the recorded versions and checksums
match the beginning of the embedded list, and applies all pending changes in
one transaction. Use only SQL that can run inside a transaction.

## Consolidating a release

1. Combine the changes in `0002.*` in order into `0002.sql` or a `0002/` directory.
   Include only changes since `0001`. Keep previous releases unchanged.
2. Remove the `0002.*` files in the same commit. Verify a fresh install and
   an upgrade from `0001` before releasing.
3. Start the next development cycle with `0003.0001.sql`.

A consolidated release has a NULL minor version in `schema_migrations`.
It replaces its development steps. A database that ran those steps needs
a fresh install or a manual transfer before switching to the release.

## Record and tag IDs in 0002.0024

This migration widens record and tag IDs, their sequences and referencing columns to
`bigint`. Subtags remain text on `tags`. Stop writers and take a backup first. Allow
downtime and free disk space for table and index rewrites, including mapping partitions,
embedding tables and WAL. Run `ANALYZE` after the upgrade to refresh column statistics.
Use the matching server and rebuild C++ clients that link against the changed ID types.

The graph projection still uses the existing AGE entry ID encoding (tag ID plus
2,147,483,649 in a 48-bit field). JavaScript clients use safe integer IDs.

## Planner statistics in 0002.0019

The upgrade sets a statistics target of 1,000 for both lookup keys on all
three tag mapping tables and their partitions. New domain partitions receive
the same targets on creation. The upgrade also raises the targets for
`hamming_distance.left_id` and `right_id`, `urls.url_domain_id`,
`url_mappings.url_id` and `session_urls_status.parent_id`.

Allow time for the migration to run column-specific `ANALYZE` on existing
data. Subsequent automatic analyses may also take longer because PostgreSQL
samples more rows. The database-wide default stays unchanged.

## Tag resolution from 0002.0016

Apply the migrations with the matching server. Stop previous writers, back up
the database and allow space for the old caches, new partitions, temporary
joins, indexes and WAL during the upgrade. A database behind 0002.0015 still
executes every earlier backfill. The migration runner checks the original
checksums and commits the pending steps together. Migration 0002.0017
reorders the active mapping primary key for record lookups and tunes the
recursive row estimate inside the alias compiler.

After the upgrade commits, check that autovacuum has caught up. Both tag
indexes cover the domain and record IDs. PostgreSQL still needs the heap
for pages it has not marked all-visible. On a restored copy with autovacuum
disabled, run the following outside a transaction before measuring search.

```sql
VACUUM (ANALYZE) idhan.active_tag_mappings;
VACUUM (ANALYZE) idhan.resolved_tag_mappings;
```

### Inputs and search

Write explicit assignments to `tag_mappings`. A matching `file_info` row
with a NULL `cluster_delete_time` makes those assignments active even before
storage completes or when a file goes missing. Marking the file deleted or
removing its metadata withdraws the active mappings, derived tags and their
counts. The explicit assignments remain available for reimport. Clearing
the deletion timestamp reapplies the current rules to those assignments.
Storage search reads the original tag ID from
`active_tag_mappings`. Its nullable `ideal_id` contains only the local
alias result. Display search matches exact visible IDs in
`active_tag_mappings_final`. Neither mode rewrites the query term.

A single domain-partitioned table, `resolved_tag_mappings`, holds candidates
from both stages. In each stage a direct flag records canonical input,
a candidate flag includes inherited tags and a visibility flag indicates
surviving support. Hidden candidates allow rules to be undone. Use
`domain_tag_mappings` or `set_tag_mappings` for inspection.

```sql
SELECT * FROM resolved_tag_mappings WHERE tag_domain_id=13 AND record_id=136;
SELECT * FROM tag_provenance(136);
SELECT record_id FROM active_tag_mappings_final WHERE tag_domain_id=13 AND tag_id=112;
```

### Relationships

Local rules live in `tag_domain_aliases`, `tag_domain_parents` and
`tag_domain_siblings`. Independent sets use the corresponding
`tag_relationship_*` tables. Assign them through `tag_relationship_set_domains`.
Direct AGE graphs mirror each source. Use INSERT, UPDATE and DELETE on the SQL
sources. TRUNCATE and direct AGE writes bypass incremental maintenance.

`domain_programs` references the local graph and an optional compiled set
selection. The same sorted list of set IDs shares one compilation across
domains. Rules apply separately to each record in each domain. The set stage
receives only the tags visible after domain processing, including parents.
Output never feeds back into an earlier stage.

Each stage flattens aliases, normalizes both endpoints of other rules,
deduplicates canonical inputs and expands inheritance and suppression.
A suppressed child cannot supply a parent within that stage. Another visible
child or explicit input can still supply it. Suppression chains span absent
intermediate tags. New cycles, alias conflicts and collapsed self-edges
abort the edit. Inspect historical PTR exceptions in `muted_ptr_rules`.

```sql
SELECT * FROM domain_programs JOIN tag_programs ON program_id=set_program;
SELECT * FROM program_paths WHERE program_id=1 AND src=112;
SELECT * FROM muted_ptr_rules ORDER BY program_id,kind,src;
```

Triggers maintain only the affected rules and records in the edit
transaction. A large change can hold a domain write lock until all affected
records are updated. Readers see a consistent, committed version. There is
no background graph publication job.

The tester can compile a hypothetical selection inside a transaction.
Pass an empty array for domain-only results. Inspect the `stage` column for
domain and merged set output. Roll back the transaction after inspection.

```sql
BEGIN ISOLATION LEVEL REPEATABLE READ;
SELECT * FROM preview_tag_rules(13::smallint, ARRAY[112,1977,38],
    ARRAY(SELECT relationship_set_id FROM tag_relationship_set_domains WHERE tag_domain_id=13),false);
ROLLBACK;
```

### AGE inspection

A tag vertex stores `tag_id`. ALIAS goes from source to target, PARENT
from child to parent and SUPPRESSES from older to younger.

With the application search path including `ag_catalog`, inspect a domain graph
in psql by substituting its ID below.

```sql
SELECT graph_name FROM tag_graphs WHERE stage = 'domain' AND tag_domain_id = 1 \gset
SELECT * FROM ag_catalog.cypher(:'graph_name', $$
    MATCH (child:Tag)-[:PARENT]->(parent:Tag)
    RETURN child.tag_id, parent.tag_id LIMIT 20
$$) AS (child_id ag_catalog.agtype, parent_id ag_catalog.agtype);
```

To regenerate the contents of an existing source graph from the relationship
tables, call `SELECT rebuild_tag_graph(graph_id) FROM tag_graphs WHERE stage = 'domain' AND tag_domain_id = 1;`.
Graph names are generated once and survive display name changes. Deleting the
owner drops its graphs, including their AGE schemas. A domain deletion leaves
independent sets intact.
