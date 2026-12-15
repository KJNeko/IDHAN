CREATE VIEW tag_siblings AS
SELECT DISTINCT d.tag_domain_id, s.older_id, s.younger_id
FROM tag_domain_relationship_sets d
         JOIN tag_relationship_siblings s USING (relationship_set_id);
