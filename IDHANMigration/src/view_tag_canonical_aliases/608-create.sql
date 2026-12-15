CREATE VIEW tag_canonical_aliases AS
SELECT p.tag_domain_id, p.source_id, p.target_id
FROM tag_alias_paths p
WHERE NOT EXISTS (SELECT
                  FROM tag_aliases a
                  WHERE a.tag_domain_id = p.tag_domain_id
                    AND a.aliased_id = p.target_id);
