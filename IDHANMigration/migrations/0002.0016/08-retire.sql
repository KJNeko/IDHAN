-- Retire every superseded writer and projection. Keep the direct SQL
-- source views and AGE inspection and repair entry points.
DROP VIEW normalized_tag_parents,normalized_tag_suppressions,normalized_set_parents,normalized_set_suppressions;
DROP VIEW normalized_domain_rules,normalized_set_rules,resolved_domain_rule_sources,resolved_set_rule_sources;
DROP VIEW domain_rule_sources,set_rule_sources,set_alias_sources;
DROP TABLE flattened_tag_aliases,flattened_set_aliases,merged_set_aliases,
    domain_rule_support,set_rule_support,expanded_domain_rules,expanded_set_rules,
    muted_domain_edges,muted_set_edges,effective_tag_aliases,effective_tag_parents,effective_tag_siblings;

DROP FUNCTION initialize_resolved_domain(),clear_resolved_domain(),invalidate_cycle_policy(),
    create_file_tag_partition(smallint),manage_domain_alias_partition(),create_domain_alias_partition(smallint),
    sync_domain_aliases(),apply_domain_alias_changes(),sync_domain_rules(),renormalize_domain_rules(),
    sync_muted_domain_edges(),expand_domain_rules(smallint),manage_domain_results(),
    visible_domain_tags(smallint,integer[],integer[]),compute_domain_results(smallint,integer[]),
    refresh_domain_results(smallint,integer[]),sync_domain_result_records(),sync_domain_result_rules(),
    sync_set_aliases(),apply_set_alias_changes(),sync_set_sources(),renormalize_set_rules(),
    sync_muted_set_edges(),expand_set_rules(smallint),manage_set_results(),
    visible_set_tags(smallint,integer[],integer[]),compute_set_results(smallint,integer[]),
    refresh_set_results(smallint,integer[]),sync_set_result_records(),sync_set_result_rules(),
    lock_assigned_set(),merge_set_sources(smallint,text,integer[]),
    schedule_tag_merge(),rebuild_next_tag_graph(),rebuild_effective_tag_graph(integer),
    compile_tag_aliases(smallint,boolean),compile_tag_rules(smallint,boolean),publish_tag_rules(tag_graphs),
    tag_alias_path(smallint,integer),supported_tags(smallint,integer[],integer[]),
    resolve_mapping_changes(),refresh_resolved_records(smallint,integer[]),finish_alias_edit(),
    apply_ideal_changes(smallint,integer[],integer[]),publish_leaf_aliases(tag_graphs,integer[]);
ALTER TABLE tag_domains
    DROP COLUMN mute_tag_cycles;
ALTER TABLE tag_graphs
    DROP COLUMN failed_revision,
    DROP COLUMN merge_error;

CREATE VIEW flattened_tag_aliases AS
SELECT d.tag_domain_id, a.src AS source_tag_id, a.ideal AS ideal_id
FROM program_aliases a
         JOIN domain_programs d ON d.local_program = a.program_id;
CREATE VIEW flattened_set_aliases AS
SELECT d.tag_domain_id, a.src AS source_tag_id, a.ideal AS ideal_id
FROM program_aliases a
         JOIN domain_programs d ON d.set_program = a.program_id;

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
