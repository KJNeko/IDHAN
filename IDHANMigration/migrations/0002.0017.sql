-- Keep the two keys used together for record refreshes adjacent. With
-- tag_id between them PG18 can choose a skip scan over every tag.
ALTER TABLE active_tag_mappings
    DROP CONSTRAINT active_tag_mappings_pkey;
ALTER TABLE active_tag_mappings
    ADD PRIMARY KEY (record_id, tag_domain_id, tag_id);

-- The two recursive walks compound the default row estimate. Most chains
-- are short. Keep small edits on the indexed path in large domains.
    ALTER FUNCTION compile_aliases(integer,integer[]) SET recursive_worktable_factor = 1;
