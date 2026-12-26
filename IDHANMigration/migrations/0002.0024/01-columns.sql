-- Views and function signatures retain the old column types.
DROP VIEW tag_siblings,
    tag_rule_sources,
    tag_parents,
    tag_aliases,
    set_tag_mappings,
    record_modified_times,
    normalized_tag_suppressions,
    normalized_tag_parents,
    normalized_domain_rules,
    program_edges,
    missing_files,
    flattened_tag_aliases,
    flattened_set_aliases,
    domain_tag_mappings,
    aliased_tag_mappings,
    active_tag_mappings_final;

DROP FUNCTION file_is_stored(file_info);
DROP FUNCTION compile_aliases(p integer, keys integer[]);
DROP FUNCTION compile_paths(p integer, k text, touched integer[]);
DROP FUNCTION compile_rules(p integer, k text, keys integer[], aliases integer[]);
DROP FUNCTION createbatchtags(namespaces text[], subtags text[]);
DROP FUNCTION describe_tag(k integer);
DROP FUNCTION duplicate_group_members(king integer);
DROP FUNCTION duplicate_king(record integer);
DROP FUNCTION edit_program(p integer, k text, keys integer[]);
DROP FUNCTION flatten_domain_aliases(d smallint);
DROP FUNCTION insert_duplicate_pair(worse_ids integer[], better_ids integer[]);
DROP FUNCTION insert_duplicate_pair(worse integer, better integer);
DROP FUNCTION invalidate_program(d smallint, p integer, local_stage boolean, aliases integer[], sources integer[]);
DROP FUNCTION pair_is_ruled(record_a integer, record_b integer);
DROP FUNCTION preview_tag_rules(d smallint, inputs integer[], selected integer[], inspect boolean);
DROP FUNCTION program_alias_path(p integer, start_id integer);
DROP FUNCTION refresh_domain_aliases(d smallint, p integer, shared integer, aliases integer[], paths parent_path[]);
DROP FUNCTION refresh_leaf_suppression(d smallint, p integer, local_stage boolean, targets integer[]);
DROP FUNCTION refresh_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean);
DROP FUNCTION refresh_mapping_records(d smallint, ids integer[], local_stage boolean, new_inputs boolean);
DROP FUNCTION remove_domain_parents(p integer, keys integer[]);
DROP FUNCTION remove_duplicate_pair(record_a integer, record_b integer);
DROP FUNCTION resolve_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean);
DROP FUNCTION resolve_program(p integer, inputs tag_input[]);
DROP FUNCTION supported_program_tags(p integer, direct integer[], candidates integer[]);
DROP FUNCTION tag_provenance(r integer);
DROP FUNCTION tag_text(tag_id_i integer);
DROP FUNCTION validate_program(p integer, roots integer[]);

ALTER SEQUENCE records_record_id_seq AS bigint;
ALTER SEQUENCE tags_tag_id_seq AS bigint;

ALTER TABLE active_tag_mappings
    ALTER COLUMN record_id TYPE bigint,
    ALTER COLUMN tag_id TYPE bigint,
    ALTER COLUMN ideal_id TYPE bigint;
ALTER TABLE file_info
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE tag_domain_aliases
    ALTER COLUMN source_tag_id TYPE bigint,
    ALTER COLUMN target_tag_id TYPE bigint;
ALTER TABLE resolved_tag_mappings
    ALTER COLUMN record_id TYPE bigint,
    ALTER COLUMN tag_id TYPE bigint;
ALTER TABLE alternative_records
    ALTER COLUMN lesser_record_id TYPE bigint,
    ALTER COLUMN greater_record_id TYPE bigint;
ALTER TABLE animation_metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE archive_map
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE archive_metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE audio_metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE duplicate_members
    ALTER COLUMN record_id TYPE bigint,
    ALTER COLUMN king_id TYPE bigint;
ALTER TABLE program_aliases
    ALTER COLUMN src TYPE bigint,
    ALTER COLUMN dst TYPE bigint,
    ALTER COLUMN ideal TYPE bigint;
ALTER TABLE hamming_distance
    ALTER COLUMN left_id TYPE bigint,
    ALTER COLUMN right_id TYPE bigint;
ALTER TABLE hamming_distance_queue
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE image_metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE image_project_metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE metadata
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE muted_ptr_rules
    ALTER COLUMN src TYPE bigint,
    ALTER COLUMN dst TYPE bigint;
ALTER TABLE program_rule_support
    ALTER COLUMN src TYPE bigint,
    ALTER COLUMN dst TYPE bigint,
    ALTER COLUMN ideal_src TYPE bigint,
    ALTER COLUMN ideal_dst TYPE bigint;
ALTER TABLE program_paths
    ALTER COLUMN src TYPE bigint,
    ALTER COLUMN dst TYPE bigint;
ALTER TABLE recommended_subscription_records
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE url_mappings
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE record_notes
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE records
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE session_url_records
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE subscriptions_log
    ALTER COLUMN record_id TYPE bigint;
ALTER TABLE tag_relationship_aliases
    ALTER COLUMN source_tag_id TYPE bigint,
    ALTER COLUMN target_tag_id TYPE bigint;
ALTER TABLE tag_counts
    ALTER COLUMN tag_id TYPE bigint;
ALTER TABLE tag_displays
    ALTER COLUMN tag_id TYPE bigint;
ALTER TABLE tag_domain_parents
    ALTER COLUMN child_tag_id TYPE bigint,
    ALTER COLUMN parent_tag_id TYPE bigint;
ALTER TABLE tag_domain_siblings
    ALTER COLUMN older_id TYPE bigint,
    ALTER COLUMN younger_id TYPE bigint;
ALTER TABLE tag_mappings
    ALTER COLUMN record_id TYPE bigint,
    ALTER COLUMN tag_id TYPE bigint;
ALTER TABLE tag_relationship_parents
    ALTER COLUMN child_tag_id TYPE bigint,
    ALTER COLUMN parent_tag_id TYPE bigint;
ALTER TABLE tag_relationship_siblings
    ALTER COLUMN older_id TYPE bigint,
    ALTER COLUMN younger_id TYPE bigint;
ALTER TABLE tags
    ALTER COLUMN tag_id TYPE bigint;
ALTER TABLE unrelated_records
    ALTER COLUMN lesser_record_id TYPE bigint,
    ALTER COLUMN greater_record_id TYPE bigint;
ALTER TABLE video_metadata
    ALTER COLUMN record_id TYPE bigint;

-- Each registered embedding model owns a separate table.
DO
$$
    DECLARE
        model integer;
    BEGIN
        FOR model IN SELECT model_id FROM embedding_models
            LOOP
                EXECUTE format('ALTER TABLE %I ALTER COLUMN record_id TYPE bigint', 'embeddings_' || model);
            END LOOP;
    END;
$$;

ALTER TYPE display_delta
    ALTER ATTRIBUTE tag_id TYPE bigint;
ALTER TYPE input_change
    ALTER ATTRIBUTE record_id TYPE bigint,
    ALTER ATTRIBUTE before_id TYPE bigint,
    ALTER ATTRIBUTE after_id TYPE bigint;
ALTER TYPE mapping_refresh_batch
    ALTER ATTRIBUTE ids TYPE bigint[];
ALTER TYPE parent_path
    ALTER ATTRIBUTE src TYPE bigint,
    ALTER ATTRIBUTE dst TYPE bigint;
ALTER TYPE set_impact
    ALTER ATTRIBUTE src TYPE bigint,
    ALTER ATTRIBUTE dst TYPE bigint;
ALTER TYPE tag_input
    ALTER ATTRIBUTE record_id TYPE bigint,
    ALTER ATTRIBUTE tag_id TYPE bigint;
