-- UNION bounds traversal even for cycles in legacy data.
CREATE VIEW tag_alias_paths AS
WITH RECURSIVE edges AS (SELECT * FROM tag_aliases),
               paths(tag_domain_id, source_id, target_id) AS (SELECT tag_domain_id, aliased_id, alias_id
                                                              FROM edges
                                                              UNION
                                                              SELECT p.tag_domain_id, p.source_id, a.alias_id
                                                              FROM paths p
                                                                       JOIN edges a
                                                                            ON a.tag_domain_id = p.tag_domain_id AND a.aliased_id = p.target_id)
SELECT *
FROM paths;
