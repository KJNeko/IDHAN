SELECT install_present_tag_triggers(relid)
FROM pg_partition_tree('tag_mappings');
