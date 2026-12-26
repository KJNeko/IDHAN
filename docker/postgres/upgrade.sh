#!/usr/bin/env bash
set -euo pipefail

source_mount=/mnt/idhan-postgres-source
source_data="$source_mount/$IDHAN_SOURCE_POSTGRES_MAJOR/docker"
upgrade_data="/var/lib/postgresql/$IDHAN_SOURCE_POSTGRES_MAJOR/docker"
source_postgres="/usr/local-pg$IDHAN_SOURCE_POSTGRES_MAJOR/bin/postgres"
target_data="/var/lib/postgresql/$IDHAN_POSTGRES_MAJOR/docker"
upgrade_lock="$(dirname "$target_data")/upgrade_in_progress.lock"

if [[ "$PGDATA" != "$target_data" ]]; then
    echo "The upgrade image uses an unexpected PostgreSQL data directory: $PGDATA" >&2
    exit 1
fi

if [[ -e "$upgrade_lock" || -e "$upgrade_data" ]]; then
    echo "The destination volume contains an incomplete upgrade. Keep it for diagnosis and retry with a fresh destination volume." >&2
    exit 1
fi

if [[ -s "$target_data/PG_VERSION" ]]; then
    if [[ "$(<"$target_data/PG_VERSION")" != "$IDHAN_POSTGRES_MAJOR" || ! -s "$target_data/global/pg_control" ]]; then
        echo "The destination contains an unexpected or incomplete PostgreSQL cluster." >&2
        exit 1
    fi
    echo "PostgreSQL $IDHAN_POSTGRES_MAJOR is already present. No upgrade needed."
    exit 0
fi

if [[ -d "$target_data" && -n "$(find "$target_data" -mindepth 1 -print -quit)" ]]; then
    echo "The destination PostgreSQL data directory is nonempty and has no PG_VERSION." >&2
    exit 1
fi

if [[ ! -s "$source_data/PG_VERSION" ]]; then
    if [[ -n "$(find "$source_mount" -mindepth 1 -print -quit)" ]]; then
        echo "The source volume is nonempty and has no PostgreSQL cluster at $source_data." >&2
        exit 1
    fi
    echo "No source cluster found. PostgreSQL will initialize a fresh database."
    exit 0
fi

if [[ -e "$source_data/postmaster.pid" ]]; then
    echo "Stop the source PostgreSQL server cleanly before upgrading its volume." >&2
    exit 1
fi

if [[ "$(<"$source_data/PG_VERSION")" != "$IDHAN_SOURCE_POSTGRES_MAJOR" ]]; then
    echo "Expected a PostgreSQL $IDHAN_SOURCE_POSTGRES_MAJOR source cluster." >&2
    exit 1
fi

if [[ -L "$source_data/pg_wal" || -n "$(find "$source_data/pg_tblspc" -mindepth 1 -print -quit)" ]]; then
    echo "Automatic migration requires WAL and tablespaces to be inside the source data directory." >&2
    exit 1
fi

install -d -o postgres -g postgres "$(dirname "$upgrade_data")"
copy=$(mktemp -d "$(dirname "$upgrade_data")/.copy.XXXXXX")
trap 'rm -rf -- "$copy"' EXIT
trap 'exit 1' INT TERM
chown postgres:postgres "$copy"

echo "Copying PostgreSQL $IDHAN_SOURCE_POSTGRES_MAJOR to the PostgreSQL $IDHAN_POSTGRES_MAJOR volume."
cp -a --reflink=auto "$source_data" "$copy/docker"
if [[ -e "$source_data/postmaster.pid" ]]; then
    echo "The source server started during the copy. Stop it before upgrading its volume." >&2
    exit 1
fi

initdb_args=$(
    gosu postgres "$source_postgres" --single -D "$copy/docker" \
        -c shared_preload_libraries= postgres <<'SQL' |
SELECT format('--locale=%s --lc-collate=%s --lc-ctype=%s --encoding=%s', datcollate, datcollate, datctype, pg_encoding_to_char(encoding)) AS idhan_initdb_args FROM pg_database WHERE datname = 'template0' AND datlocprovider = 'c';
SQL
    sed -n 's/.*idhan_initdb_args = "\([^"]*\)".*/\1/p'
)
if [[ -z "$initdb_args" ]]; then
    echo "Could not determine the source cluster's libc locale and encoding." >&2
    exit 1
fi

if [[ "$IDHAN_SOURCE_POSTGRES_MAJOR" == 18 && "$IDHAN_POSTGRES_MAJOR" == 19 ]]; then
    echo "Preparing IDHAN functions for the PG19 schema restore."
    gosu postgres "$source_postgres" --single -j -D "$copy/docker" \
        -c shared_preload_libraries= -c exit_on_error=on "${POSTGRES_DB:-postgres}" <<'SQL'
DO $$
BEGIN
    IF pg_catalog.to_regprocedure('idhan.tag_text(integer, text)') IS NOT NULL THEN
        ALTER FUNCTION idhan.tag_text(integer, text) SET search_path TO pg_catalog, idhan, pg_temp;
    END IF;
END;
$$;

SQL
fi

mv -T -- "$copy/docker" "$upgrade_data"
rmdir "$copy"
trap - EXIT INT TERM

PGAUTO_ONESHOT=yes POSTGRES_INITDB_ARGS="$initdb_args" \
    /usr/local/bin/docker-entrypoint.sh postgres -c shared_preload_libraries=pg_stat_statements 2>&1 |
    sed -uE "s/(PASSWORD ')[^']*(')/\\1[redacted]\\2/g"

if [[ -e "$upgrade_lock" || -e "$upgrade_data" || ! -s "$target_data/PG_VERSION" ||
      ! -s "$target_data/global/pg_control" ||
      "$(<"$target_data/PG_VERSION")" != "$IDHAN_POSTGRES_MAJOR" ]]; then
    echo "The upgrade helper exited without completing the PostgreSQL upgrade." >&2
    exit 1
fi
