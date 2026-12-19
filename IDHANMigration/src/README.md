# Database migrations

[0001](../migrations/0001) installs the schema through the former migration 734.
Each component keeps its tables, functions, indexes, seed rows and constraints
together. Files run in filename order, so use zero-padded prefixes.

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

## Domain mapping input

Migration `0002.0009` replaces the `file_tag_mappings` view from `0002.0007`
with a table partitioned by tag domain. The migration blocks source writes
while it copies assignments with a matching `file_info` row and builds indexes.
The table preserves original tag IDs. Write to the source tables only.

Mapping triggers maintain the affected keys in each batch, including writes
directly to a domain partition. Adding or removing file metadata updates the
assignments for that record across domains. Both paths lock the same record
before reading the other source. Use DELETE for removals since TRUNCATE
bypasses these triggers.

File metadata may precede storage or remain after deletion. Active searches
continue to use the stricter `file_is_stored` check. Removing a `file_info`
row removes its cached assignments and leaves `tag_mappings` intact.

Migration `0002.0012` stores the local alias result in `file_tag_mappings.ideal_id`.
NULL means the original `tag_id` still applies. Mapping and file imports look up
the flattened aliases after taking shared domain graph locks. Edits to the
flattened aliases update matching source tags in the same transaction. The
initial backfill locks the cache while it populates existing rows. It then
clusters each partition by its primary key, which rewrites the table and
indexes. Allow maintenance time and temporary disk space for that operation.

The record-first primary key supports imports and removals. The existing
`(tag_id, record_id)` index finds assignments for each changed alias.
Partitions reserve 20% of each page at load time so edits to the unindexed
`ideal_id` can use heap-only updates. For reverse lookups, start with the
ideal index on `flattened_tag_aliases` and use the original tag IDs to find
mappings. Include explicit assignments of the ideal itself when appropriate.

Use `aliased_tag_mappings` for the distinct input to domain parent rules.
If A and B both resolve to C, their original rows survive independently.
The view returns C once per record and domain, even when C is also explicit.
Relationship sets and the existing active search projection remain separate.

```sql
SELECT tag_id FROM aliased_tag_mappings
WHERE tag_domain_id = 13 AND record_id = 123 ORDER BY tag_id;
```

## Incremental domain aliases

Migration `0002.0010` replaces the materialized views from `0002.0008` with
`flattened_tag_aliases`, partitioned by domain. Existing domain names such as
`flattened_tag_aliases_domain_13` now refer to table partitions. The migration
recomputes each domain from its source rules, including any pending edits.

Write to `tag_domain_aliases` using INSERT, UPDATE or DELETE. After the graph
trigger locks the affected domains, a statement trigger follows incoming edges
from the changed sources and resolves each dependent against the current rules.
The results are visible in the same transaction. TRUNCATE skips this maintenance.
Deleting a domain drops its partition.

A → B → C produces A → C and B → C. Cycles are muted and incoming aliases
resolve to the first cycle member reached. Shared sets, parent and sibling rules,
and record mappings are separate stages. The background job still processes
effective graph changes.

Migration `0002.0011` removes AGE alias edges by source. The primary keys of
both domain and set rules guarantee one outgoing alias per source within
each graph. Parent and suppression edge removal still matches both endpoints.

Compare the cache against the full domain calculation with this query.
A consistent domain returns zero rows.

```sql
SELECT source_tag_id, cached.ideal_id AS cached_id, expected.ideal_id AS expected_id
FROM (SELECT source_tag_id, ideal_id FROM flattened_tag_aliases WHERE tag_domain_id = 13) cached
FULL JOIN flatten_domain_aliases(13::smallint) expected USING (source_tag_id)
WHERE cached.ideal_id IS DISTINCT FROM expected.ideal_id;
```

## Domain parent and suppression normalization

Migration `0002.0013` maintains `domain_rule_support` from local rules and
flattened domain aliases. Write to `tag_domain_parents` or `tag_domain_siblings`.
Each original rule keeps its own row even when both endpoints resolve to
the same tag or several rules resolve to the same pair. Indexes on both
original endpoints locate dependencies when an alias changes. Indexes in
both directions on the normalized endpoints support cycle checks.

Read `normalized_tag_parents` and `normalized_tag_suppressions` for distinct
direct edges. Suppression runs from `older_id` to `younger_id`. Both views
exclude self-edges and edges on cycles, including mixed cycles. The
`muted_domain_edges` table tracks cyclic pairs. Editing a rule can restore
an edge without changing its original source. The existing effective merge
continues to validate strict domains against the original rules.

These views precede transitive expansion, application to records and
relationship sets. Source AGE graphs retain the original edges. Domain and
set graphs have composite indexes for exact parent and suppression removal.

```sql
SELECT child_tag_id, parent_tag_id FROM normalized_tag_parents WHERE tag_domain_id = 13;
SELECT older_id, younger_id FROM normalized_tag_suppressions WHERE tag_domain_id = 13;
```

## Domain results

Migration `0002.0014` expands parents and suppressions separately into
`expanded_domain_rules`. Each rule edit compares the domain's direct pairs
after cycle handling and expands changed sources and their predecessors.
The initial load blocks source writes while it populates each domain and
builds indexes. Allow space for candidate rows, both indexes, temporary files and WAL.

`domain_tag_mappings` stores one row per domain, record and candidate tag.
Candidates include aliased explicit assignments and all inherited parents.
`suppressed` is true for a blocked tag or a parent that lost all visible
support. A parent remains eligible if explicit or supplied by another visible
child. Removing all paths to a candidate removes its row.

Statement triggers process changes to file mappings and normalized rules.
Suppression edits that cannot affect inheritance update flags directly.
Otherwise triggers recheck affected records in batches and write only
the differences. Changes affecting many records can take seconds.

This stage ends before relationship sets. Membership follows `file_info`, so
the existing stored-file search projection remains separate.

```sql
SELECT record_id FROM domain_tag_mappings
WHERE tag_domain_id = 13 AND tag_id = 112 AND NOT suppressed
ORDER BY record_id LIMIT 50;

SELECT tag_id, suppressed FROM domain_tag_mappings
WHERE tag_domain_id = 13 AND record_id = 136 ORDER BY tag_id;
```

## Tag graph ownership

Migration `0002.0003` moves private rules to `tag_domain_aliases`, `tag_domain_parents`
and `tag_domain_siblings`. Independent sets keep their IDs. Only explicit subscriptions
appear in `tag_domain_relationship_sets`. The compatibility views `tag_aliases`,
`tag_parents` and `tag_siblings` still expose the union of direct relationships.
They discard provenance, so a merge must read the separate sources.

Each domain has a `domain` graph and a separate `effective` graph. Each independent
set has a `set` graph. The schema creates the effective graph empty and leaves
`built_revision` null until a merge publishes it. A change to the domain, a
subscription or a subscribed set advances the effective graph's requested
`revision`. Only read a current graph when `built_revision = revision`.

Write the relational rules with INSERT, UPDATE or DELETE. Statement triggers
maintain the two source graph types in the same transaction. TRUNCATE and
direct AGE writes bypass this maintenance. The projection uses AGE label
tables and graph ID functions, so run the graph integration test when upgrading
AGE. A tag vertex stores `tag_id`. ALIAS goes from source to target, PARENT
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

## Effective tags and search

Migration `0002.0004` builds the first effective revision for every domain.
Plan a maintenance window. The backfill locks relationship and active mapping
writes, creates temporary tables and builds two indexes over the resolved rows.
Allow space for those rows, indexes, temporary files and WAL.

The merge reads the relational sources behind the AGE graphs. Domain aliases
take precedence on the same input. The merge flattens local aliases first,
then applies the subscribed sets to their output. Conflicting shared targets
fail the merge. It normalizes both ends of parent and suppression rules and
expands each kind transitively. The effective AGE graph and indexed SQL tables
publish together. To explore the result, use `stage = 'effective'` in the
Cypher example above.

New domains reject cycles by default. The migration enables
`tag_domains.mute_tag_cycles` for domains where it encounters historical cycles.
Those domains omit the cyclic edges from the effective graph and retain the
original rules. Changing the flag requests a new merge.

`active_tag_mappings` holds explicit on-disk tags for stored searches.
`resolved_tag_mappings` holds visible tags for display searches. A suppressed
child stops supplying parents unless another visible child or explicit mapping
supports them. Mapping and file changes refresh affected records against the
published rules. `tag_counts` tracks both projections.

Domains with at most 10,000 active mappings and 5,000 direct rules merge
inside the edit transaction. Larger domains queue a full rebuild. The server
worker coalesces pending edits and locks the domain graph during a rebuild,
so writes to that domain can wait. Readers continue to see the last successful
revision. For queued edits, check publication separately from edit success.

```sql
SELECT tag_domain_id, graph_name, revision, built_revision, failed_revision, merge_error
FROM tag_graphs WHERE stage = 'effective' ORDER BY tag_domain_id;
```

If `failed_revision = revision`, the worker skips that revision until the
next edit. Correct the source rules or explicitly retry a domain with
`SELECT rebuild_effective_tag_graph(13);` using the appropriate domain ID.
