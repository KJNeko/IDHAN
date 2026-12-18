# Database migrations

[0001](../migrations/0001) installs the schema through the former migration 734.
Each component keeps its tables, functions, indexes, seed rows and constraints
together. Files run in filename order, so use zero-padded prefixes.

## Development

Add changes under [migrations](../migrations) using the next release number
and a four-digit step. The first change after `0001` is `0002.0001.sql`, then
`0002.0002.sql`. Use a directory such as `0002.0003/` for a multipart change.
End statements with semicolons and omit transaction control. Use unqualified
names so the configured search path selects the application schema.

The build embeds each version and its SHA-256 checksum. At startup the server
locks the schema for migration, verifies that the recorded versions and checksums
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
The same applies to databases using the former `idhan_info` system.
