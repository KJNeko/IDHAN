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
