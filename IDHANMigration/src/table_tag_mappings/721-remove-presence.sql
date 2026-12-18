-- The row trigger on the root owns its partition clones.
DROP TRIGGER IF EXISTS remove_moved_tags ON tag_mappings;

-- Statement triggers were installed independently on the root and each partition.
DO
$$
    DECLARE
        relation REGCLASS;
    BEGIN
        FOR relation IN SELECT relid FROM pg_partition_tree('tag_mappings')
            LOOP
                EXECUTE format('DROP TRIGGER IF EXISTS add_present_tag_mappings ON %s', relation);
                EXECUTE format('DROP TRIGGER IF EXISTS add_moved_tags ON %s', relation);
            END LOOP;
    END;
$$;
