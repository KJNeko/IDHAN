-- A parent change can add or remove a candidate that itself suppresses
-- other tags. When all suppressed tags are leaves, no blocked tag can
-- interrupt inheritance. Only the parent and its suppression targets change.
CREATE FUNCTION refresh_set_parent(d smallint, p integer, child bigint, parent bigint) RETURNS void
    LANGUAGE plpgsql
    SET jit = off
    SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    children bigint[];
    blockers bigint[];
    targets  bigint[];
    changed  bigint[];
    amount   bigint;
BEGIN
    SELECT coalesce(array_agg(src), '{}')
    INTO children
    FROM program_paths
    WHERE program_id = p
      AND kind = 'parent'
      AND dst = parent;
    -- If the last path disappeared, a surviving direct assignment keeps
    -- its existing visibility. No new parent needs a blocker lookup.
    IF cardinality(children) > 0 THEN
        SELECT array_agg(src)
        INTO blockers
        FROM program_paths
        WHERE program_id = p
          AND kind = 'suppresses'
          AND dst = parent;
    END IF;
    SELECT array_agg(dst)
    INTO targets
    FROM program_paths
    WHERE program_id = p
      AND kind = 'suppresses'
      AND src = parent;

    -- Only a direct input can consume a changed closure pair. A different
    -- input may still imply the parent after this path disappears.
    WITH affected AS MATERIALIZED (SELECT m.record_id,
                                          child = ANY (children) OR EXISTS (SELECT
                                                                            FROM resolved_tag_mappings a
                                                                            WHERE a.tag_domain_id = d
                                                                              AND a.record_id = m.record_id
                                                                              AND a.tag_id = ANY (children)
                                                                              AND a.set_direct)  AS inherited,
                                          blockers IS NULL OR NOT EXISTS (SELECT
                                                                          FROM resolved_tag_mappings b
                                                                          WHERE b.tag_domain_id = d
                                                                            AND b.record_id = m.record_id
                                                                            AND b.tag_id = ANY (blockers)
                                                                            AND b.set_candidate) AS visible
                                   FROM resolved_tag_mappings m
                                   WHERE m.tag_domain_id = d
                                     AND m.tag_id = child
                                     AND m.set_direct),
         delta AS (
             MERGE INTO resolved_tag_mappings m USING affected a
                 ON m.tag_domain_id = d AND m.record_id = a.record_id AND m.tag_id = parent
                 WHEN MATCHED AND (m.set_direct OR m.set_candidate = a.inherited) THEN DO NOTHING
                 WHEN MATCHED AND NOT a.inherited AND NOT m.domain_candidate THEN DELETE
                 WHEN MATCHED THEN UPDATE SET set_candidate = a.inherited, final_visible = a.inherited AND a.visible
                 WHEN NOT MATCHED AND a.inherited THEN
                     INSERT VALUES (a.record_id, parent, d, false, false, false, false, true, a.visible)
                     RETURNING a.record_id, coalesce(new.final_visible::int, 0) -
                                            coalesce(old.final_visible::int, 0) AS n)
    SELECT array_agg(record_id) FILTER (WHERE targets IS NOT NULL), sum(n)
    INTO changed, amount
    FROM delta;

    IF amount <> 0 THEN
        INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
        VALUES (d, parent, 0, amount)
        ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
            SET display_count = tag_counts.display_count + excluded.display_count;
    END IF;
    IF changed IS NULL THEN RETURN; END IF;

    -- program_paths contains transitive suppression, including paths
    -- through a parent which is itself hidden.
    WITH desired AS MATERIALIZED (SELECT m.record_id,
                                         m.tag_id,
                                         NOT EXISTS (SELECT
                                                     FROM program_paths s
                                                              JOIN resolved_tag_mappings b
                                                                   ON b.tag_domain_id = d AND b.record_id = m.record_id
                                                                       AND b.tag_id = s.src AND b.set_candidate
                                                     WHERE s.program_id = p
                                                       AND s.kind = 'suppresses'
                                                       AND s.dst = m.tag_id) AS visible
                                  FROM unnest(changed) a(record_id)
                                           JOIN resolved_tag_mappings m USING (record_id)
                                  WHERE m.tag_domain_id = d
                                    AND m.tag_id = ANY (targets)
                                    AND m.set_candidate),
         delta AS (
             UPDATE resolved_tag_mappings m SET final_visible = a.visible
                 FROM desired a WHERE m.tag_domain_id = d AND m.record_id = a.record_id
                     AND m.tag_id = a.tag_id AND m.final_visible <> a.visible
                 RETURNING m.tag_id, CASE WHEN m.final_visible THEN 1 ELSE -1 END AS n)
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM delta
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET display_count = tag_counts.display_count + excluded.display_count;
END;
$$;
