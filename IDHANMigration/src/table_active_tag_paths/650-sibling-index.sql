CREATE INDEX active_sibling_targets ON active_tag_paths (tag_domain_id, target_id) WHERE sibling;
