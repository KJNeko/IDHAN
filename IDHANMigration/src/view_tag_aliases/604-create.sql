CREATE VIEW tag_aliases AS
SELECT DISTINCT d.tag_domain_id, a.source_tag_id AS aliased_id, a.target_tag_id AS alias_id
FROM tag_domain_relationship_sets d
         JOIN tag_relationship_aliases a USING (relationship_set_id);
