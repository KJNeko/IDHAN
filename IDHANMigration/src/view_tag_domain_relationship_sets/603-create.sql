CREATE VIEW tag_domain_relationship_sets AS
SELECT owner_domain_id AS tag_domain_id, relationship_set_id
FROM tag_relationship_sets
WHERE scope = 'local'
UNION ALL
SELECT tag_domain_id, relationship_set_id
FROM tag_relationship_set_domains;
