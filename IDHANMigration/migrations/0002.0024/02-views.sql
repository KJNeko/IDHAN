CREATE FUNCTION file_is_stored(info file_info) RETURNS boolean
    LANGUAGE sql
    IMMUTABLE PARALLEL SAFE
RETURN info.cluster_id IS NOT NULL AND info.cluster_store_time IS NOT NULL AND info.cluster_delete_time IS NULL;

CREATE VIEW active_tag_mappings_final AS
SELECT record_id, tag_id, tag_domain_id
FROM resolved_tag_mappings
WHERE final_visible;

CREATE VIEW aliased_tag_mappings AS
SELECT DISTINCT tag_domain_id, record_id, coalesce(ideal_id, tag_id) AS tag_id
FROM active_tag_mappings;

CREATE VIEW domain_tag_mappings AS
SELECT tag_domain_id, record_id, tag_id, NOT domain_visible AS suppressed
FROM resolved_tag_mappings
WHERE domain_candidate;

CREATE VIEW flattened_set_aliases AS
SELECT d.tag_domain_id, a.src AS source_tag_id, a.ideal AS ideal_id
FROM program_aliases a
         JOIN domain_programs d ON d.set_program = a.program_id;

CREATE VIEW flattened_tag_aliases AS
SELECT d.tag_domain_id, a.src AS source_tag_id, a.ideal AS ideal_id
FROM program_aliases a
         JOIN domain_programs d ON d.local_program = a.program_id;

CREATE VIEW missing_files AS
SELECT record_id
FROM file_info
WHERE ((cluster_id IS NULL) AND (cluster_delete_time IS NULL));

CREATE VIEW program_edges AS
SELECT DISTINCT program_id, kind, ideal_src AS src, ideal_dst AS dst
FROM program_rule_support;

CREATE VIEW normalized_domain_rules AS
SELECT d.tag_domain_id, e.kind, e.src, e.dst
FROM program_edges e
         JOIN domain_programs d ON d.local_program = e.program_id;

CREATE VIEW normalized_tag_parents AS
SELECT tag_domain_id, src AS child_tag_id, dst AS parent_tag_id
FROM normalized_domain_rules
WHERE kind = 'parent';

CREATE VIEW normalized_tag_suppressions AS
SELECT tag_domain_id, src AS older_id, dst AS younger_id
FROM normalized_domain_rules
WHERE kind = 'suppresses';

CREATE VIEW record_modified_times AS
SELECT fi.record_id,
       LEAST(fi.file_mtime, url_time.source_time) AS modified_time
FROM (file_info fi
    LEFT JOIN LATERAL ( SELECT min(ut.source_time) AS source_time
                        FROM (url_mappings um
                            JOIN url_times ut USING (url_id))
                        WHERE (um.record_id = fi.record_id)) url_time ON (true));

CREATE VIEW set_tag_mappings AS
SELECT tag_domain_id, record_id, tag_id, NOT final_visible AS suppressed
FROM resolved_tag_mappings
WHERE set_candidate;

CREATE VIEW tag_aliases AS
SELECT tag_domain_id, source_tag_id AS aliased_id, target_tag_id AS alias_id
FROM tag_domain_aliases
UNION
SELECT tag_domain_id, source_tag_id, target_tag_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_aliases USING (relationship_set_id);

CREATE VIEW tag_parents AS
SELECT tag_domain_id, child_tag_id AS child_id, parent_tag_id AS parent_id
FROM tag_domain_parents
UNION
SELECT tag_domain_id, child_tag_id, parent_tag_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_parents USING (relationship_set_id);

CREATE VIEW tag_rule_sources AS
SELECT tag_domain_id, 0 AS set_id, 'alias'::text AS kind, source_tag_id AS src, target_tag_id AS dst
FROM tag_domain_aliases
UNION ALL
SELECT tag_domain_id, 0, 'parent', child_tag_id, parent_tag_id
FROM tag_domain_parents
UNION ALL
SELECT tag_domain_id, 0, 'suppresses', older_id, younger_id
FROM tag_domain_siblings
UNION ALL
SELECT NULL, relationship_set_id, 'alias', source_tag_id, target_tag_id
FROM tag_relationship_aliases
UNION ALL
SELECT NULL, relationship_set_id, 'parent', child_tag_id, parent_tag_id
FROM tag_relationship_parents
UNION ALL
SELECT NULL, relationship_set_id, 'suppresses', older_id, younger_id
FROM tag_relationship_siblings;

CREATE VIEW tag_siblings AS
SELECT tag_domain_id, older_id, younger_id
FROM tag_domain_siblings
UNION
SELECT tag_domain_id, older_id, younger_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_siblings USING (relationship_set_id);
