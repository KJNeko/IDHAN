# PostgreSQL storage

Both Compose deployments default to PostgreSQL 18 with pgvector. The default volume
is `<project>_idhan_pg18_data`. This deliberately leaves the old upgrade source
and PG19 volumes untouched. A new volume starts empty.

To reuse an existing PG18 cluster, set `IDHAN_POSTGRES_VOLUME` to its Docker
volume name. For a bind mount, set `IDHAN_POSTGRES_STORAGE` to the absolute path
containing `18/docker`. Changing `IDHAN_POSTGRES_MAJOR` selects a different
image and default volume. Compose does not convert database files across majors.
Use a logical dump and restore for a downgrade.

# PostgreSQL memory settings

Both Compose deployments assume a minimum of **8 GB total RAM** inside the VM or
LXC container. Budget roughly 2 GB for IDHAN, depending on the modules loaded.
On an 8 GB guest, the default 1.5 GB of PostgreSQL shared buffers leaves about
4.5 GB for the OS, filesystem cache, database connections and other work.

These settings do not enforce memory limits. The cache estimate includes shared
buffers and filesystem cache. Concurrent sorts, hashes and maintenance workers
can each use additional memory.

| Guest RAM      | Shared buffers | Estimated cache | Work memory | Maintenance memory |
|----------------|----------------|-----------------|-------------|--------------------|
| 8 GB (default) | 1536 MB        | 4 GB            | 8 MB        | 256 MB             |
| 16 GB          | 4 GB           | 12 GB           | 16 MB       | 1 GB               |

The defaults match [8gb.env](8gb.env). For a 16 GB guest, copy the four settings
from [16gb.env](16gb.env) into the repository root's `.env` file. Keep any existing
storage, version and deployment settings. Recreate the PostgreSQL service during
a maintenance window to apply the changes.

Both profiles assume SSD storage. If the host limits I/O, adjust
`IDHAN_PG_EFFECTIVE_IO_CONCURRENCY` and `IDHAN_PG_MAINTENANCE_IO_CONCURRENCY`
from their defaults of 200. Allow disk space for WAL growth beyond the 8 GB checkpoint target.
The 1 GB shared memory limit applies to Docker's `/dev/shm`. It does not reserve
1 GB of RAM at startup.

## Apache AGE on PostgreSQL 18

Production, development and API tests build the PostgreSQL image from
[Dockerfile.age](Dockerfile.age). It adds Apache AGE 1.7.0 to pgvector and checks
the PG18 source archive against Apache's SHA-512 digest. From the repository
root, run `docker compose build idhan-postgres` before recreating the database
service. Use `-f docker-compose-dev.yml` for development. Keep
`IDHAN_POSTGRES_MAJOR` at 18 and use a PG18 data directory.

For an external PG18 server, install the [PG18 build of AGE](https://age.apache.org/download/)
and include `age` in `session_preload_libraries` for every IDHAN connection.
For example, an administrator can configure the default role and database with
the following SQL if there are no other session libraries to preserve.

```sql
ALTER ROLE idhan IN DATABASE "idhan-db" SET session_preload_libraries = 'age';
```

Reconnect for the change to apply. Keep `pg_stat_statements` in
`shared_preload_libraries`. IDHAN creates the extension at startup. If the
application role lacks permission, run `CREATE EXTENSION IF NOT EXISTS age;`
as an administrator in the target database and grant the role `USAGE` on
`ag_catalog`. AGE owns that schema. IDHAN searches it after the application
and extension schemas so existing SQL keeps its usual name resolution.
