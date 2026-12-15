INSERT INTO tag_relationship_siblings (relationship_set_id, older_id, younger_id)
SELECT s.relationship_set_id, p.older_id, p.younger_id
FROM tag_siblings p
         JOIN tag_relationship_sets s ON s.owner_domain_id = p.tag_domain_id;
