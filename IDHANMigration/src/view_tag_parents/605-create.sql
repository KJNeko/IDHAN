CREATE VIEW tag_parents AS
SELECT DISTINCT d.tag_domain_id, p.child_tag_id AS child_id, p.parent_tag_id AS parent_id
FROM tag_domain_relationship_sets d
         JOIN tag_relationship_parents p USING (relationship_set_id);
