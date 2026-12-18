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
