# Migrations

Each database object lives in its own directory, and every migration file changes **exactly one
object**. This makes an object's whole history visible at a glance.

## Layout

Directories are named `<type>_<object>`:

| Prefix          | Holds                                                                                                                                                             |
|-----------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `table_<name>/` | A table and everything that modifies it: `CREATE TABLE`, `ALTER TABLE`, its indexes, data seeds, `DROP TABLE`.                                                    |
| `view_<name>/`  | A view and its rebuilds.                                                                                                                                          |
| `func_<name>/`  | One function and all its `CREATE OR REPLACE` revisions. A trigger function's `CREATE TRIGGER` binding lives here too (a trigger exists only to run its function). |
| `misc_<name>/`  | Things that are not a domain object `misc_extensions/` (pgcrypto, pg_trgm), `misc_idhan_info/` (migration bookkeeping).                                           |

Inside a directory, each file is one change: `NNN-<description>.sql`, e.g. `013-create.sql`,
`051-alter.sql`, `090-index.sql`, `070-rewrite.sql`.

## Ordering

`NNN` is a **global, zero-padded** migration number. Files run in ascending numeric order across **all** directories.
Ordering is computed from the numeric prefix of the filename (see
`../cmake_modules/GenerateMigrations.cmake`), Two files sharing a number is invalid. Non-Concurrent numbers are allowed.

## Adding a migration

1. Find the current highest number across every directory.
2. Create your file as `<max+1>-<description>.sql` inside the target object's directory (creating
   the directory if the object is new).
3. Keep it to **one object**. If a change touches two tables, it is two migrations.

## Rules

- One migration per file. Do not do two 'CREATE X' in a single file.
- Triggers should be setup in the file they are being triggered against (put it in the table's folder)

## Tag relationship migration (558–622)

These migrations run together. The runner uses a single nontransactional connection,
so 558 opens the transaction and 622 commits it. Run the sequence on one connection.
Allow downtime for exclusive locks on the mapping, domain, relationship and file
tables. A copy mismatch or a cycle in the imported graph aborts the transaction.
The final view definition is repeatable if the process stops before recording 622.

Keep explicit record tags in `tag_mappings`. Store direct relationships in
`tag_relationship_aliases`, `tag_relationship_parents`, and
`tag_relationship_siblings`. The server writes domain edits to the set whose
`owner_domain_id` matches that domain.

Each domain owns one private set and can subscribe to shared sets through
`tag_relationship_set_domains`. Parents combine across sets. An alias has one
direct target per source in each domain. Sets may repeat the same edge.
Many sources can point to the same target. With A → B and B → C, A resolves to C.
Removing B → C restores A → B. Explicitly setting A → C replaces only A's local
edge, so removing B → C afterwards leaves A pointing to C.
A subscription introducing conflicting targets or a cycle is rejected.

The read-only `tag_sibling_groups` view groups connected direct pairs within
each domain before alias resolution. Its `group_id` is the smallest member ID
and can change when pairs are added or removed. The `tag_ids` array is sorted
by ID for display. Only the directed pairs determine suppression.

Sibling edges point from older to younger. A visible older tag suppresses
every younger tag reachable in the same domain, even through absent tags.
An older tag is never inferred from a younger tag. Unrelated tags can coexist.
The stored mapping remains available for storage searches. Hidden tags cannot
support parent mappings. The combined child-to-parent and older-to-younger
graph must remain acyclic after aliases are resolved.

## Indexed tag relationships (625–660)

Run the migrations on a single connection. Plan a maintenance window for
the reverse index on all mapping partitions (625) and the file presence
backfill (643–649). Both block writes. On the local PTR copy the reverse
index used 17 GB for 595 million mappings. The presence table and its indexes
used 617 MB for 6 million mappings. Size this table for the number of mappings
with a matching `file_info` row, which can vary widely between installations.

The three derived graph tables are installed together in 626–642.
Statement triggers keep them consistent with the definitions in the same
transaction. A transaction advisory lock serializes relationship changes,
including shared subscriptions. Readers see the previous committed state
until the transaction commits. A conflicting target or a cycle aborts the
statement along with its derived changes.

- `active_tag_aliases` keeps the direct hop alongside the resolved terminal.
  Editing an alias follows incoming links to find the sources to resolve again.
- `active_tag_edges` merges canonical parent and sibling pairs. Alias edits
  compare direct definitions in the affected domain because either endpoint
  can move. Duplicate support across sets preserves the edge.
- `active_tag_paths` stores reachability separately for the two kinds of edge.
  Only changed sources and their predecessors need new paths. Parent paths
  keep the last hop for provenance and independent support.

`present_tag_mappings` stores explicit mapping keys for records with file
metadata. Inserts work in either order, including direct partition imports.
Foreign keys remove stale keys. Migrations 656–659 cover record reassignment.
Use ordinary DML with triggers enabled for imports and removals.

Display queries can start with a record or a target tag. The candidate view
combines direct tags, aliases, inherited tags and inherited tags of aliases.
Only younger siblings and their ancestors require record-level suppression
checks. When neither endpoint can be inherited, migration 660 uses an
indexed lookup for explicit or aliased older tags. The final view
deduplicates competing paths. The existing `tag_counts`
view counts these results and present storage keys on demand. Relationship
edits write no per-record mappings or counters and need no background refresh.
