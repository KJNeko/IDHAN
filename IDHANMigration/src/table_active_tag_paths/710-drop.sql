-- Keep writers out until the refresh triggers are removed and new domains
-- no longer install presence triggers. Commit in migration 734.
BEGIN;
LOCK TABLE tag_domains, tag_relationship_sets, tag_relationship_set_domains,
    tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings,
    file_info, tag_mappings IN ACCESS EXCLUSIVE MODE;

DROP TABLE IF EXISTS active_tag_paths CASCADE;
