-- Last step of the transaction opened in 558. A restart between COMMIT
-- and recording this migration can safely repeat the view definition.
CREATE OR REPLACE VIEW tag_counts AS
SELECT tag_id,
       tag_domain_id,
       COUNT(*) FILTER (WHERE stored)     AS storage_count,
       COUNT(*) FILTER (WHERE NOT stored) AS display_count
FROM (SELECT tag_id, tag_domain_id, TRUE AS stored
      FROM active_tag_mappings
      UNION ALL
      SELECT tag_id, tag_domain_id, FALSE
      FROM active_tag_mappings_final) contributions
GROUP BY tag_id, tag_domain_id;
COMMIT;
