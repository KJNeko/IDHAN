DO
$$
    DECLARE
        domain SMALLINT;
    BEGIN
        FOR domain IN SELECT tag_domain_id FROM tag_domains
            LOOP
                PERFORM refresh_tag_aliases(domain, NULL);
                PERFORM refresh_tag_edges(domain);
            END LOOP;
    END;
$$;
