-- Run with psql in a fresh session. Only temporary objects are created.
\set ON_ERROR_STOP on
BEGIN ISOLATION LEVEL REPEATABLE READ;
SET LOCAL search_path = idhan, public, ag_catalog;
CREATE TEMP TABLE benchmark_clock AS SELECT clock_timestamp() AS started;
\ir active_aliases.sql
CREATE TEMP TABLE benchmark_setup AS
SELECT round(extract(epoch FROM clock_timestamp() - started) * 1000, 2) AS setup_ms
FROM benchmark_clock;

CREATE TEMP TABLE benchmark_timings (
    batch_size integer, tagged integer, input_rows bigint, canonical_rows bigint,
    output_rows bigint, run integer, elapsed_ms numeric
);

DO $timing$
DECLARE
    sample_ids bigint[];
    batch      bigint[];
    n integer;
    mapped integer;
    raw_count bigint;
    canonical_count bigint;
    result_count bigint;
    started_at timestamptz;
    elapsed numeric;
BEGIN
    -- Use nested batches from the same 1,000 stored files across all domains.
    SELECT array_agg(record_id ORDER BY hashint8(record_id), record_id)
    INTO sample_ids
    FROM (
        SELECT record_id FROM file_info
        WHERE cluster_id IS NOT NULL AND cluster_store_time IS NOT NULL AND cluster_delete_time IS NULL
        ORDER BY hashint8(record_id), record_id
        LIMIT 1000
    ) sample;

    FOREACH n IN ARRAY ARRAY[1, 10, 100, 1000] LOOP
        EXIT WHEN n > coalesce(cardinality(sample_ids), 0);
        batch := sample_ids[1:n];
        SELECT count(DISTINCT record_id), count(*) INTO mapped, raw_count
        FROM active_tag_mappings WHERE record_id = ANY(batch);
        SELECT count(*) INTO canonical_count
        FROM benchmark_active_tags WHERE record_id = ANY(batch);

        FOR trial IN 0..5 LOOP
            started_at := clock_timestamp();
            SELECT count(*) INTO result_count FROM pg_temp.benchmark_resolve_tags(batch);
            elapsed := extract(epoch FROM clock_timestamp() - started_at) * 1000;
            IF trial > 0 THEN
                INSERT INTO benchmark_timings VALUES
                    (n, mapped, raw_count, canonical_count, result_count, trial, elapsed);
            END IF;
        END LOOP;
    END LOOP;
END;
$timing$;

SELECT * FROM benchmark_setup;
SELECT batch_size, tagged, input_rows, canonical_rows, output_rows,
       round(min(elapsed_ms), 3) AS min_ms,
       percentile_disc(0.5) WITHIN GROUP (ORDER BY elapsed_ms) AS median_ms,
       round(max(elapsed_ms), 3) AS max_ms,
       round(1000 * batch_size / nullif(percentile_disc(0.5) WITHIN GROUP (ORDER BY elapsed_ms), 0)) AS records_per_sec
FROM benchmark_timings
GROUP BY batch_size, tagged, input_rows, canonical_rows, output_rows
ORDER BY batch_size;
ROLLBACK;
