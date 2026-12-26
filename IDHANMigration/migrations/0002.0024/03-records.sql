CREATE OR REPLACE FUNCTION create_embedding_model_table() RETURNS trigger
    LANGUAGE plpgsql
AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS embeddings_%s ( record_id bigint PRIMARY KEY
        REFERENCES records (record_id) ON DELETE CASCADE,
        embedding halfvec(%s) NOT NULL )', new.model_id, new.model_dimensions);
    IF new.model_dimensions <= 4000 THEN
        EXECUTE format('CREATE INDEX IF NOT EXISTS embeddings_%s_hnsw ON embeddings_%s
            USING hnsw (embedding halfvec_cosine_ops)', new.model_id, new.model_id);
    ELSE
        RAISE WARNING 'embedding model % has % dimensions, above pgvector''s HNSW limit of 4000; searches over it will be unindexed',
            new.model_name, new.model_dimensions;
    END IF;
    RETURN new;
END;
$$;

CREATE FUNCTION duplicate_group_members(king bigint) RETURNS SETOF bigint
    LANGUAGE sql
    STABLE
AS
$$
SELECT record_id
FROM duplicate_members
WHERE king_id = king
UNION ALL
SELECT king
WHERE NOT EXISTS (SELECT 1 FROM duplicate_members WHERE record_id = king);
$$;

CREATE FUNCTION duplicate_king(record bigint) RETURNS bigint
    LANGUAGE sql
    STABLE
AS
$$
SELECT COALESCE((SELECT king_id FROM duplicate_members WHERE record_id = record), record);
$$;

CREATE FUNCTION insert_duplicate_pair(worse_ids bigint[], better_ids bigint[]) RETURNS void
    LANGUAGE plpgsql
AS
$$
DECLARE
    pair_index INTEGER;
BEGIN
    IF worse_ids IS NULL OR better_ids IS NULL
        OR cardinality(worse_ids) <> cardinality(better_ids)
        OR array_position(worse_ids, NULL) IS NOT NULL
        OR array_position(better_ids, NULL) IS NOT NULL THEN
        RAISE EXCEPTION 'Duplicate pair arrays must have the same length and contain no nulls';
    END IF;
    FOR pair_index IN 1..cardinality(worse_ids)
        LOOP
            PERFORM insert_duplicate_pair(worse_ids[pair_index], better_ids[pair_index]);
        END LOOP;
END;
$$;

CREATE FUNCTION insert_duplicate_pair(worse bigint, better bigint) RETURNS void
    LANGUAGE plpgsql
AS
$$
DECLARE
    worse_root   bigint;
    better_root  bigint;
    new_root     bigint;
    moved_ids    bigint[];
    affected_ids bigint[];
BEGIN
    PERFORM pg_advisory_xact_lock(16609, 1);
    IF worse = better THEN
        RETURN;
    END IF;
    worse_root := duplicate_king(worse);
    better_root := duplicate_king(better);
    new_root := better_root;
    IF worse_root = better_root THEN
        IF worse <> worse_root THEN
            RETURN;
        END IF;
        new_root := better;
    END IF;
    INSERT INTO duplicate_members (record_id, king_id)
    VALUES (new_root, new_root)
    ON CONFLICT (record_id) DO NOTHING;
    IF worse = worse_root THEN
        WITH moved AS ( UPDATE duplicate_members SET king_id = new_root
            WHERE king_id = worse_root
            RETURNING record_id)
        SELECT array_agg(record_id)
        INTO moved_ids
        FROM moved;
        INSERT INTO duplicate_members (record_id, king_id)
        VALUES (worse, new_root)
        ON CONFLICT (record_id) DO NOTHING;
        moved_ids := COALESCE(moved_ids, ARRAY [worse]);
        INSERT INTO alternative_records (lesser_record_id, greater_record_id)
        SELECT LEAST(new_root, other_id), GREATEST(new_root, other_id)
        FROM (SELECT CASE
                         WHEN lesser_record_id = worse_root THEN greater_record_id
                         ELSE lesser_record_id END AS other_id
              FROM alternative_records
              WHERE lesser_record_id = worse_root
                 OR greater_record_id = worse_root) rulings
        WHERE other_id <> new_root
        ON CONFLICT DO NOTHING;
        DELETE FROM alternative_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root;
        INSERT INTO unrelated_records (lesser_record_id, greater_record_id)
        SELECT LEAST(new_root, other_id), GREATEST(new_root, other_id)
        FROM (SELECT CASE
                         WHEN lesser_record_id = worse_root THEN greater_record_id
                         ELSE lesser_record_id END AS other_id
              FROM unrelated_records
              WHERE lesser_record_id = worse_root
                 OR greater_record_id = worse_root) rulings
        WHERE other_id <> new_root
        ON CONFLICT DO NOTHING;
        DELETE FROM unrelated_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root;
    ELSE
        SELECT array_agg(record_id)
        INTO affected_ids
        FROM (SELECT duplicate_group_members(worse_root) AS record_id
              UNION
              SELECT duplicate_group_members(better_root)) members;
        UPDATE duplicate_members SET king_id = new_root WHERE record_id = worse;
        moved_ids := ARRAY [worse];
    END IF;
    DELETE
    FROM hamming_distance
    WHERE (left_id = ANY (moved_ids) OR right_id = ANY (moved_ids))
      AND pair_is_ruled(left_id, right_id);
    IF affected_ids IS NOT NULL THEN
        INSERT INTO hamming_distance_queue (record_id)
        SELECT unnest(affected_ids)
        ON CONFLICT (record_id) DO NOTHING;
    END IF;
END;
$$;

CREATE OR REPLACE FUNCTION normalize_ruled_pair() RETURNS trigger
    LANGUAGE plpgsql
AS
$$
DECLARE
    lesser_king  bigint := duplicate_king(new.lesser_record_id);
    greater_king bigint := duplicate_king(new.greater_record_id);
BEGIN
    IF lesser_king = greater_king THEN
        RETURN NULL;
    END IF;
    new.lesser_record_id := LEAST(lesser_king, greater_king);
    new.greater_record_id := GREATEST(lesser_king, greater_king);
    RETURN new;
END;
$$;

CREATE FUNCTION pair_is_ruled(record_a bigint, record_b bigint) RETURNS boolean
    LANGUAGE sql
    STABLE
AS
$$
WITH roots AS MATERIALIZED (SELECT duplicate_king(record_a) AS a, duplicate_king(record_b) AS b)
SELECT roots.a = roots.b
           OR EXISTS (SELECT 1
                      FROM alternative_records alternative
                      WHERE alternative.lesser_record_id = LEAST(roots.a, roots.b)
                        AND alternative.greater_record_id = GREATEST(roots.a, roots.b))
           OR EXISTS (SELECT 1
                      FROM unrelated_records unrelated
                      WHERE unrelated.lesser_record_id = LEAST(roots.a, roots.b)
                        AND unrelated.greater_record_id = GREATEST(roots.a, roots.b))
FROM roots;
$$;

CREATE FUNCTION remove_duplicate_pair(record_a bigint, record_b bigint) RETURNS boolean
    LANGUAGE plpgsql
AS
$$
DECLARE
    affected_ids bigint[];
    removed      bigint;
BEGIN
    PERFORM pg_advisory_xact_lock(16609, 1);
    SELECT record_id
    INTO removed
    FROM duplicate_members
    WHERE record_id <> king_id
      AND ((record_id = record_a AND king_id = record_b) OR (record_id = record_b AND king_id = record_a));
    IF removed IS NULL THEN
        RETURN FALSE;
    END IF;
    SELECT array_agg(record_id)
    INTO affected_ids
    FROM duplicate_group_members(duplicate_king(removed)) AS member(record_id);
    UPDATE duplicate_members SET king_id = removed WHERE record_id = removed;
    INSERT INTO hamming_distance_queue (record_id)
    SELECT unnest(affected_ids)
    ON CONFLICT (record_id) DO NOTHING;
    RETURN TRUE;
END;
$$;
