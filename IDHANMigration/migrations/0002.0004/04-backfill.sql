-- An existing cyclic import must not prevent startup. Opt in only domains
-- that actually need compatibility handling. An ambiguous set merge still fails.
LOCK TABLE tag_domains, tag_relationship_sets, tag_relationship_set_domains,
    tag_domain_aliases, tag_domain_parents, tag_domain_siblings,
    tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings,
    active_tag_mappings IN SHARE ROW EXCLUSIVE MODE;

CREATE INDEX active_tag_mappings_by_domain ON active_tag_mappings (tag_domain_id, record_id);
DO
$$
    DECLARE
        d smallint;
    BEGIN
        FOR d IN SELECT tag_domain_id FROM tag_domains ORDER BY tag_domain_id
            LOOP
                RAISE LOG 'Building effective graph for domain %', d;
                BEGIN
                    PERFORM rebuild_effective_tag_graph(d);
                EXCEPTION
                    WHEN raise_exception THEN
                        IF SQLERRM NOT LIKE 'Cycle detected%' THEN
                            RAISE;
                        END IF;
                        RAISE WARNING 'Muting historical cycles in domain %: %',d,SQLERRM;
                        UPDATE tag_domains SET mute_tag_cycles= true WHERE tag_domain_id = d;
                        PERFORM rebuild_effective_tag_graph(d);
                END;
            END LOOP;
    END;
$$;
ALTER TABLE resolved_tag_mappings
    ADD PRIMARY KEY (record_id, tag_domain_id, tag_id);
CREATE INDEX resolved_tag_mappings_by_tag ON resolved_tag_mappings (tag_id, tag_domain_id, record_id);
ANALYZE resolved_tag_mappings;

CREATE TABLE tag_counts AS
SELECT tag_domain_id, tag_id, coalesce(storage_count, 0) storage_count, coalesce(display_count, 0) display_count
FROM (SELECT tag_domain_id, tag_id, count(*) storage_count FROM active_tag_mappings GROUP BY 1, 2) s
         FULL JOIN (SELECT tag_domain_id, tag_id, count(*) display_count FROM resolved_tag_mappings GROUP BY 1, 2) v
                   USING (tag_domain_id, tag_id);
ALTER TABLE tag_counts
    ADD PRIMARY KEY (tag_id, tag_domain_id);
ALTER TABLE tag_counts
    ADD FOREIGN KEY (tag_domain_id) REFERENCES tag_domains ON DELETE CASCADE;
ANALYZE tag_counts;
