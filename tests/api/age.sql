\set ON_ERROR_STOP on
-- Run against the disposable API database after IDHAN has bootstrapped it.
SET search_path = idhan, public, ag_catalog;
SELECT create_graph('idhan_age_test');
SELECT * FROM cypher('idhan_age_test', $$
    CREATE (:Tag {name: 'kitten'})-[:PARENT]->(:Tag {name: 'cat'})
$$) AS (result agtype);

-- A new backend must be able to parse Cypher without an explicit LOAD.
\connect -
SET search_path = idhan, public, ag_catalog;
SELECT count(*) = 1 AS found_parent FROM cypher('idhan_age_test', $$
    MATCH (:Tag {name: 'kitten'})-[:PARENT]->(parent:Tag {name: 'cat'})
    RETURN parent
$$) AS (parent agtype) \gset
SELECT drop_graph('idhan_age_test', true);
\if :found_parent
\else
    DO $$ BEGIN RAISE EXCEPTION 'Expected one parent tag'; END $$;
\endif
