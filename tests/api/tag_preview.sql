-- Exercise alternate set selections while a published revision exists.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts = on;
DO
$$
    DECLARE
        d         smallint;
        s         integer;
        t         integer[];
        result    integer[];
        published bigint;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO t
        FROM createbatchtags(array_fill('preview'::text, ARRAY [5]), ARRAY ['a','b','c','d','e']);
        INSERT INTO tag_domain_aliases VALUES (d, t[1], t[2]);
        INSERT INTO tag_relationship_aliases VALUES (s, t[2], t[3]);
        INSERT INTO tag_relationship_parents VALUES (s, t[3], t[4]);
        INSERT INTO tag_relationship_siblings VALUES (s, t[3], t[5]);
        SELECT built_revision INTO published FROM tag_graphs WHERE tag_domain_id = d AND stage = 'domain';

        SELECT array_agg(tag_id ORDER BY tag_text)
        INTO result
        FROM preview_tag_rules(d, ARRAY [t[1],t[5]], '{}', false)
        WHERE kind = 'visible';
        ASSERT result = ARRAY [t[2],t[5]];
        ASSERT (SELECT count(*) FROM preview_tag_rules(d, ARRAY [t[3]], ARRAY [s], true) WHERE set_id = s) = 3;
        SELECT array_agg(tag_id ORDER BY tag_text)
        INTO result
        FROM preview_tag_rules(d, ARRAY [t[1],t[5]], ARRAY [s], false)
        WHERE kind = 'visible'
          AND stage = 'sets';
        ASSERT result = ARRAY [t[3],t[4]];
        ASSERT NOT EXISTS(SELECT FROM idhan.tag_relationship_set_domains WHERE tag_domain_id = d);
        ASSERT (SELECT ideal_id FROM flattened_tag_aliases WHERE tag_domain_id = d) = t[2];
        ASSERT (SELECT set_program IS NULL FROM domain_programs WHERE tag_domain_id = d);
        ASSERT (SELECT built_revision FROM tag_graphs WHERE stage = 'domain' AND tag_domain_id = d) = published;
    END;
$$;
ROLLBACK;
