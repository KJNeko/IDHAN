-- One atomic repair for the retired 668–708 tag experiments. Stop writers first.
-- Keep the definitions here self-contained so the migration runner can execute
-- the same SQL on any installation without replaying unrelated migrations.
DO
$repair$
    DECLARE
        domain_id SMALLINT;
    BEGIN
        -- On 667 (including fresh installations) and after a successful repair this is a view.
        IF EXISTS (SELECT
                   FROM pg_class
                   WHERE oid = 'tag_domain_relationship_sets'::regclass
                     AND relkind = 'v') THEN
            RETURN;
        END IF;

        LOCK TABLE tag_domains, tag_relationship_sets, tag_domain_relationship_sets,
            tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings
            IN ACCESS EXCLUSIVE MODE;

        DROP FUNCTION IF EXISTS refresh_tag_domain_relationships(SMALLINT);
        DROP TABLE IF EXISTS tag_graph_revision;
        DROP VIEW tag_relationship_rules;

        ALTER TABLE tag_relationship_sets
            ADD COLUMN scope           TEXT,
            ADD COLUMN owner_domain_id SMALLINT UNIQUE REFERENCES tag_domains ON DELETE CASCADE;

        -- 686 renamed private sets to their domain names. Never take a set away
        -- from another domain. A renamed or missing private set gets an empty replacement.
        UPDATE tag_relationship_sets s
        SET owner_domain_id = d.tag_domain_id
        FROM tag_domains d
        WHERE s.name = d.domain_name
          AND NOT EXISTS (SELECT
                          FROM tag_domain_relationship_sets a
                          WHERE a.relationship_set_id = s.relationship_set_id
                            AND a.tag_domain_id <> d.tag_domain_id);

        -- Allow names to swap, but abort on a collision with a surviving shared name.
        ALTER TABLE tag_relationship_sets
            DROP CONSTRAINT tag_relationship_sets_name_key;

        UPDATE tag_relationship_sets
        SET scope = CASE WHEN owner_domain_id IS NULL THEN 'shared' ELSE 'local' END,
            name  = CASE WHEN owner_domain_id IS NULL THEN name ELSE 'domain:' || owner_domain_id END;

        INSERT INTO tag_relationship_sets (name, scope, owner_domain_id)
        SELECT 'domain:' || d.tag_domain_id, 'local', d.tag_domain_id
        FROM tag_domains d
        WHERE NOT EXISTS (SELECT FROM tag_relationship_sets s WHERE s.owner_domain_id = d.tag_domain_id);

        ALTER TABLE tag_relationship_sets
            ADD UNIQUE (name),
            ALTER COLUMN scope SET NOT NULL,
            ADD CHECK (scope IN ('local', 'shared')),
            ADD CHECK ((scope = 'local') = (owner_domain_id IS NOT NULL)),
            ADD UNIQUE (relationship_set_id, scope);

        CREATE TABLE tag_relationship_set_domains
        (
            relationship_set_id INTEGER  NOT NULL,
            tag_domain_id       SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
            scope               TEXT GENERATED ALWAYS AS ('shared'::TEXT) STORED,
            FOREIGN KEY (relationship_set_id, scope)
                REFERENCES tag_relationship_sets (relationship_set_id, scope) ON DELETE CASCADE,
            PRIMARY KEY (relationship_set_id, tag_domain_id)
        );

        -- Only the assignments surviving 684 are available. Local membership is implicit.
        INSERT INTO tag_relationship_set_domains (relationship_set_id, tag_domain_id)
        SELECT relationship_set_id, tag_domain_id
        FROM tag_domain_relationship_sets
                 JOIN tag_relationship_sets USING (relationship_set_id)
        WHERE scope = 'shared';

        ALTER TABLE tag_domain_relationship_sets
            RENAME TO experimental_tag_assignments;

        CREATE VIEW tag_domain_relationship_sets AS
        SELECT owner_domain_id AS tag_domain_id, relationship_set_id
        FROM tag_relationship_sets
        WHERE scope = 'local'
        UNION ALL
        SELECT tag_domain_id, relationship_set_id
        FROM tag_relationship_set_domains;

        CREATE OR REPLACE VIEW tag_aliases AS
        SELECT DISTINCT d.tag_domain_id, a.source_tag_id AS aliased_id, a.target_tag_id AS alias_id
        FROM tag_domain_relationship_sets d
                 JOIN tag_relationship_aliases a USING (relationship_set_id);

        CREATE OR REPLACE VIEW tag_parents AS
        SELECT DISTINCT d.tag_domain_id, p.child_tag_id AS child_id, p.parent_tag_id AS parent_id
        FROM tag_domain_relationship_sets d
                 JOIN tag_relationship_parents p USING (relationship_set_id);

        CREATE OR REPLACE VIEW tag_siblings AS
        SELECT DISTINCT d.tag_domain_id, s.older_id, s.younger_id
        FROM tag_domain_relationship_sets d
                 JOIN tag_relationship_siblings s USING (relationship_set_id);

        DROP TABLE experimental_tag_assignments;

        CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS TRIGGER AS
        $$
        BEGIN
            EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)',
                           'tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id);
            PERFORM install_present_tag_triggers(format('tag_mappings_domain_%s', NEW.tag_domain_id)::regclass);
            INSERT INTO tag_relationship_sets (name, scope, owner_domain_id)
            VALUES ('domain:' || NEW.tag_domain_id, 'local', NEW.tag_domain_id);
            RETURN NEW;
        END;
        $$ LANGUAGE plpgsql;

        -- 695–708 removed the projections atomically. Earlier experimental versions
        -- retained the tables, but their contents may be stale.
        IF to_regclass('active_tag_aliases') IS NULL THEN
            CREATE TABLE active_tag_aliases
            (
                tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
                source_id     INTEGER  NOT NULL,
                direct_id     INTEGER  NOT NULL,
                target_id     INTEGER  NOT NULL,
                PRIMARY KEY (tag_domain_id, source_id)
            );
            CREATE INDEX ON active_tag_aliases (tag_domain_id, direct_id);
            CREATE INDEX ON active_tag_aliases (tag_domain_id, target_id) INCLUDE (source_id);

            -- Canonical direct edges. Multiple raw definitions may support the same edge.
            CREATE TABLE active_tag_edges
            (
                tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
                sibling       BOOLEAN  NOT NULL,
                source_id     INTEGER  NOT NULL,
                target_id     INTEGER  NOT NULL,
                PRIMARY KEY (tag_domain_id, source_id, sibling, target_id)
            );
            CREATE INDEX ON active_tag_edges (tag_domain_id, target_id, sibling);

            -- Keep the last hop for parent provenance. Sibling suppression needs only reachability.
            CREATE TABLE active_tag_paths
            (
                tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
                sibling       BOOLEAN  NOT NULL,
                source_id     INTEGER  NOT NULL,
                target_id     INTEGER  NOT NULL,
                origin_id     INTEGER  NOT NULL,
                PRIMARY KEY (tag_domain_id, source_id, sibling, target_id, origin_id)
            );
            CREATE INDEX ON active_tag_paths (tag_domain_id, target_id, sibling) INCLUDE (source_id);

            CREATE INDEX active_sibling_targets ON active_tag_paths (tag_domain_id, target_id) WHERE sibling;

            CREATE OR REPLACE VIEW tag_canonical_aliases AS
            SELECT tag_domain_id, source_id, target_id
            FROM active_tag_aliases;

            CREATE OR REPLACE VIEW tag_canonical_parents AS
            SELECT tag_domain_id, source_id AS child_id, target_id AS parent_id
            FROM active_tag_edges
            WHERE NOT sibling;

            CREATE OR REPLACE VIEW tag_parent_paths AS
            SELECT tag_domain_id, source_id AS child_id, origin_id, target_id AS parent_id
            FROM active_tag_paths
            WHERE NOT sibling;

            CREATE OR REPLACE VIEW tag_sibling_paths AS
            SELECT tag_domain_id, source_id AS older_id, target_id AS younger_id
            FROM active_tag_paths
            WHERE sibling;

            CREATE OR REPLACE VIEW active_tag_mappings AS
            SELECT m.record_id,
                   m.tag_id,
                   m.tag_domain_id,
                   a.target_id                     AS ideal_tag_id,
                   COALESCE(a.target_id, m.tag_id) AS effective_tag_id
            FROM present_tag_mappings m
                     LEFT JOIN active_tag_aliases a ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id;

            CREATE VIEW active_tag_mappings_parents AS
            SELECT DISTINCT m.record_id, p.parent_id AS tag_id, p.origin_id, m.tag_domain_id
            FROM active_tag_mappings m
                     JOIN tag_parent_paths p
                          ON p.tag_domain_id = m.tag_domain_id AND p.child_id = m.effective_tag_id;

            -- Separate the four ways to reach a visible tag so the planner can start
            -- at either index on present_tag_mappings. Deduplicate after expansion.
            CREATE VIEW tag_display_candidates AS
            SELECT m.record_id, m.tag_id, m.tag_domain_id
            FROM present_tag_mappings m
            WHERE NOT EXISTS (SELECT
                              FROM active_tag_aliases a
                              WHERE a.tag_domain_id = m.tag_domain_id
                                AND a.source_id = m.tag_id)
            UNION ALL
            SELECT m.record_id, a.target_id, m.tag_domain_id
            FROM present_tag_mappings m
                     JOIN active_tag_aliases a
                          ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id
            UNION ALL
            SELECT m.record_id, p.target_id, m.tag_domain_id
            FROM present_tag_mappings m
                     JOIN active_tag_paths p
                          ON p.tag_domain_id = m.tag_domain_id AND p.source_id = m.tag_id
            WHERE NOT p.sibling
            UNION ALL
            SELECT m.record_id, p.target_id, m.tag_domain_id
            FROM present_tag_mappings m
                     JOIN active_tag_aliases a
                          ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id
                     JOIN active_tag_paths p ON p.tag_domain_id = a.tag_domain_id AND p.source_id = a.target_id
            WHERE NOT p.sibling;

            -- Only younger siblings and parents they could support need record-level resolution.
            CREATE VIEW tag_suppression_targets AS
            SELECT tag_domain_id, target_id
            FROM active_tag_paths
            WHERE sibling
            UNION ALL
            SELECT s.tag_domain_id, p.target_id
            FROM active_tag_paths s
                     JOIN active_tag_paths p
                          ON p.tag_domain_id = s.tag_domain_id AND p.source_id = s.target_id
            WHERE s.sibling
              AND NOT p.sibling;

            CREATE VIEW resolved_sibling_mappings AS
            WITH siblings AS MATERIALIZED (SELECT * FROM tag_sibling_paths),
                 candidates AS (SELECT record_id, tag_domain_id, effective_tag_id AS tag_id, NULL::INTEGER AS origin_id
                                FROM active_tag_mappings
                                UNION ALL
                                SELECT record_id, tag_domain_id, tag_id, origin_id
                                FROM active_tag_mappings_parents),
                 records AS (SELECT record_id,
                                    tag_domain_id,
                                    array_agg(tag_id ORDER BY tag_id, origin_id)    AS tags,
                                    array_agg(origin_id ORDER BY tag_id, origin_id) AS origins
                             FROM candidates
                             GROUP BY record_id, tag_domain_id)
            SELECT r.record_id, visible.tag_id, r.tag_domain_id
            FROM records r
                     CROSS JOIN LATERAL (
                -- An inherited tag needs at least one visible origin. Recheck support
                -- after suppression until stable. Validation guarantees an acyclic graph.
                WITH RECURSIVE support AS (SELECT DISTINCT t.tag_id, t.origin_id
                                           FROM unnest(r.tags, r.origins) t(tag_id, origin_id)),
                               conflicts AS (SELECT older_id, younger_id
                                             FROM siblings
                                             WHERE tag_domain_id = r.tag_domain_id
                                               AND older_id = ANY (r.tags)
                                               AND younger_id = ANY (r.tags)),
                               steps(tags, previous)
                                   AS (SELECT ARRAY(SELECT DISTINCT tag_id FROM support ORDER BY tag_id),
                                              NULL::INTEGER[]
                                       UNION ALL
                                       SELECT ARRAY(
                                                      SELECT DISTINCT s.tag_id
                                                      FROM support s
                                                      WHERE (s.origin_id IS NULL OR s.origin_id = ANY (v.tags))
                                                        AND NOT EXISTS (SELECT
                                                                        FROM conflicts c
                                                                        WHERE c.younger_id = s.tag_id
                                                                          AND c.older_id = ANY (v.tags))
                                                      ORDER BY s.tag_id
                                              ),
                                              v.tags
                                       FROM steps v
                                       WHERE tags IS DISTINCT FROM previous
                                         AND EXISTS (SELECT FROM conflicts))
                SELECT unnest(tags) AS tag_id
                FROM steps
                WHERE tags = previous
                   OR NOT EXISTS (SELECT FROM conflicts)
                ) visible;

            CREATE OR REPLACE VIEW active_tag_mappings_final AS
            SELECT DISTINCT c.record_id, c.tag_id, c.tag_domain_id
            FROM tag_display_candidates c
            WHERE (c.tag_domain_id, c.tag_id) NOT IN (SELECT tag_domain_id, target_id FROM tag_suppression_targets)
               OR tag_survives_suppression(c.record_id, c.tag_domain_id, c.tag_id);

            CREATE OR REPLACE VIEW tag_counts AS
            SELECT tag_id,
                   tag_domain_id,
                   COUNT(*) FILTER (WHERE stored)     AS storage_count,
                   COUNT(*) FILTER (WHERE NOT stored) AS display_count
            FROM (SELECT tag_id, tag_domain_id, TRUE AS stored
                  FROM active_tag_mappings
                  UNION ALL
                  SELECT tag_id, tag_domain_id, FALSE
                  FROM active_tag_mappings_final) contributions
            GROUP BY tag_id, tag_domain_id;
        ELSE
            TRUNCATE active_tag_paths, active_tag_edges, active_tag_aliases;
        END IF;

        -- Restore the definitions in effect at 667, including cycle diagnostics.
        -- Quote tag text so a newline or quote in a tag cannot forge another log line.
        CREATE FUNCTION tag_cycle_label(id INTEGER) RETURNS TEXT
            LANGUAGE sql
            STABLE AS
        $$
        SELECT format('#%s %s', $1, to_json(tag_text))
        FROM tags
        WHERE tag_id = $1;
        $$;

        -- Follow direct hops, including uncommitted edits. For an unresolved alias
        -- discard any incoming prefix and close the loop at the first repeated tag.
        CREATE FUNCTION tag_cycle_alias_chain(domain SMALLINT, first_id INTEGER) RETURNS TEXT
            LANGUAGE plpgsql
            STABLE AS
        $$
        DECLARE
            ids        INTEGER[] := ARRAY [first_id];
            current_id INTEGER   := first_id;
            repeated   INTEGER;
        BEGIN
            LOOP
                SELECT direct_id
                INTO current_id
                FROM active_tag_aliases
                WHERE tag_domain_id = domain
                  AND source_id = current_id;
                EXIT WHEN NOT FOUND;
                repeated := array_position(ids, current_id);
                ids := array_append(ids, current_id);
                IF repeated IS NOT NULL THEN
                    ids := ids[repeated:];
                    EXIT;
                END IF;
            END LOOP;
            RETURN (SELECT string_agg(tag_cycle_label(id), ' -[alias]-> ' ORDER BY ord)
                    FROM unnest(ids) WITH ORDINALITY AS chain(id, ord));
        END;
        $$;

        -- Run only after validation has found a root on a cycle. Breadth-first
        -- search retains one predecessor per tag even in a graph with many diamonds.
        CREATE FUNCTION describe_tag_cycle(domain SMALLINT, start_id INTEGER) RETURNS TEXT
            LANGUAGE plpgsql
            STABLE AS
        $$
        DECLARE
            frontier     INTEGER[] := ARRAY [start_id];
            predecessors JSONB     := '{}'::JSONB;
            additions    JSONB;
            dst          INTEGER   := start_id;
            src          INTEGER;
            raw_src      INTEGER;
            raw_dst      INTEGER;
            is_sibling   BOOLEAN;
            relationship TEXT;
            description  TEXT      := tag_cycle_label(start_id);
            definitions  TEXT[]    := '{}';
        BEGIN
            WHILE NOT predecessors ? start_id::text
                LOOP
                    SELECT array_agg(id), jsonb_object_agg(id, prior)
                    INTO frontier, additions
                    FROM (SELECT target_id AS id, min(source_id) AS prior
                          FROM active_tag_edges
                          WHERE tag_domain_id = domain
                            AND source_id = ANY (frontier)
                            AND NOT predecessors ? target_id::text
                          GROUP BY target_id) step;
                    IF frontier IS NULL THEN RETURN description; END IF;
                    predecessors := predecessors || additions;
                END LOOP;

            -- Walk back to the start. A single canonical edge can be supported by
            -- several definitions. Prefer an aliased one to explain a collapsed edge.
            LOOP
                src := (predecessors ->> dst::text)::integer;
                SELECT sibling
                INTO STRICT is_sibling
                FROM active_tag_edges
                WHERE tag_domain_id = domain
                  AND source_id = src
                  AND target_id = dst
                ORDER BY sibling
                LIMIT 1;
                relationship := CASE WHEN is_sibling THEN 'older-to-younger' ELSE 'child-to-parent' END;
                description := tag_cycle_label(src) || ' -[' || relationship || ']-> ' || description;

                SELECT r.a, r.b
                INTO raw_src, raw_dst
                FROM (SELECT child_id, parent_id
                      FROM tag_parents
                      WHERE tag_domain_id = domain
                        AND NOT is_sibling
                      UNION ALL
                      SELECT older_id, younger_id
                      FROM tag_siblings
                      WHERE tag_domain_id = domain
                        AND is_sibling) r(a, b)
                         LEFT JOIN active_tag_aliases x ON x.tag_domain_id = domain AND x.source_id = r.a
                         LEFT JOIN active_tag_aliases y ON y.tag_domain_id = domain AND y.source_id = r.b
                WHERE COALESCE(x.target_id, r.a) = src
                  AND COALESCE(y.target_id, r.b) = dst
                  AND (r.a <> src OR r.b <> dst)
                ORDER BY r.a, r.b
                LIMIT 1;
                IF FOUND THEN
                    definitions := array_prepend(format('stored %s (#%s -> #%s) resolves as [%s] -> [%s]',
                                                        relationship, raw_src, raw_dst,
                                                        tag_cycle_alias_chain(domain, raw_src),
                                                        tag_cycle_alias_chain(domain, raw_dst)), definitions);
                END IF;
                EXIT WHEN src = start_id;
                dst := src;
            END LOOP;
            RETURN array_to_string(array_prepend(description, definitions), ' | ');
        END;
        $$;

        CREATE OR REPLACE FUNCTION refresh_tag_aliases(domain SMALLINT, sources INTEGER[]) RETURNS VOID
            LANGUAGE plpgsql AS
        $$
        DECLARE
            affected   INTEGER[];
            unresolved INTEGER;
        BEGIN
            -- NULL means subscriptions changed or this is the initial backfill.
            IF sources IS NULL THEN
                SELECT array_agg(id)
                INTO sources
                FROM (SELECT aliased_id AS id
                      FROM tag_aliases
                      WHERE tag_domain_id = domain
                      UNION
                      SELECT source_id
                      FROM active_tag_aliases
                      WHERE tag_domain_id = domain) ids;
            END IF;
            IF sources IS NULL THEN RETURN; END IF;

            IF EXISTS (SELECT
                       FROM tag_aliases
                       WHERE tag_domain_id = domain
                         AND aliased_id = ANY (sources)
                       GROUP BY aliased_id
                       HAVING COUNT(*) > 1) THEN
                RAISE EXCEPTION 'Conflicting alias targets in tag domain %', domain;
            END IF;

            -- Apply only the direct changes. A deletion leaves the former source as
            -- the terminal tag for its incoming links.
            MERGE INTO active_tag_aliases a
            USING (SELECT aliased_id, alias_id
                   FROM tag_aliases
                   WHERE tag_domain_id = domain
                     AND aliased_id = ANY (sources)) e
            ON a.tag_domain_id = domain AND a.source_id = e.aliased_id
            WHEN MATCHED AND a.direct_id <> e.alias_id THEN
                UPDATE SET direct_id = e.alias_id
            WHEN NOT MATCHED BY TARGET THEN
                INSERT VALUES (domain, e.aliased_id, e.alias_id, e.alias_id)
            WHEN NOT MATCHED BY SOURCE AND a.tag_domain_id = domain AND a.source_id = ANY (sources) THEN DELETE;

            WITH RECURSIVE incoming(id) AS (SELECT unnest(sources)
                                            UNION
                                            SELECT a.source_id
                                            FROM incoming i
                                                     JOIN active_tag_aliases a
                                                          ON a.tag_domain_id = domain AND a.direct_id = i.id)
            SELECT array_agg(id)
            INTO affected
            FROM incoming;

            -- Walk backwards from terminals. Every affected alias must have exactly
            -- one terminal, including when several edited chains meet in this batch.
            WITH RECURSIVE
                resolved_aliases(id, terminal) AS (SELECT a.source_id, COALESCE(t.target_id, a.direct_id)
                                                   FROM active_tag_aliases a
                                                            LEFT JOIN active_tag_aliases t
                                                                      ON t.tag_domain_id = domain AND t.source_id = a.direct_id
                                                   WHERE a.tag_domain_id = domain
                                                     AND a.source_id = ANY (affected)
                                                     AND (t.source_id IS NULL OR NOT t.source_id = ANY (affected))
                                                   UNION ALL
                                                   SELECT a.source_id, r.terminal
                                                   FROM resolved_aliases r
                                                            JOIN active_tag_aliases a
                                                                 ON a.tag_domain_id = domain AND a.direct_id = r.id),
                changed AS (
                    UPDATE active_tag_aliases a SET target_id = r.terminal
                        FROM resolved_aliases r
                        WHERE a.tag_domain_id = domain AND a.source_id = r.id AND a.target_id <> r.terminal)
            SELECT a.source_id
            INTO unresolved
            FROM active_tag_aliases a
            WHERE a.tag_domain_id = domain
              AND a.source_id = ANY (affected)
              AND NOT EXISTS (SELECT FROM resolved_aliases r WHERE r.id = a.source_id)
            LIMIT 1;

            IF FOUND THEN
                RAISE EXCEPTION 'Cycle detected in tag aliases in domain % | %',
                    domain, tag_cycle_alias_chain(domain, unresolved);
            END IF;
        END;
        $$;

        CREATE OR REPLACE FUNCTION refresh_tag_paths(domain SMALLINT, changed INTEGER[]) RETURNS VOID
            LANGUAGE plpgsql AS
        $$
        DECLARE
            roots       INTEGER[];
            cycle_start INTEGER;
        BEGIN
            IF changed IS NULL THEN RETURN; END IF;

            -- Any new cycle has to traverse a changed edge. Include both kinds of
            -- dependency here, but never mix them in the stored paths.
            WITH RECURSIVE walk(root, id) AS (SELECT source_id, target_id
                                              FROM active_tag_edges
                                              WHERE tag_domain_id = domain
                                                AND source_id = ANY (changed)
                                              UNION
                                              SELECT w.root, e.target_id
                                              FROM walk w
                                                       JOIN active_tag_edges e
                                                            ON e.tag_domain_id = domain AND e.source_id = w.id)
            SELECT root
            INTO cycle_start
            FROM walk
            WHERE root = id
            LIMIT 1;

            IF FOUND THEN
                RAISE EXCEPTION 'Cycle detected in effective parent or sibling relationships in domain % | %',
                    domain, describe_tag_cycle(domain, cycle_start);
            END IF;

            -- Use the old closure before removing any paths. A newly connected
            -- subtree is covered by the source of its first changed edge.
            SELECT array_agg(id)
            INTO roots
            FROM (SELECT unnest(changed) AS id
                  UNION
                  SELECT source_id
                  FROM active_tag_paths
                  WHERE tag_domain_id = domain
                    AND target_id = ANY (changed)) r;

            DELETE FROM active_tag_paths WHERE tag_domain_id = domain AND source_id = ANY (roots);
            WITH RECURSIVE paths(sibling, root, target, origin) AS (SELECT sibling, source_id, target_id, source_id
                                                                    FROM active_tag_edges
                                                                    WHERE tag_domain_id = domain
                                                                      AND source_id = ANY (roots)
                                                                    UNION
                                                                    SELECT p.sibling,
                                                                           p.root,
                                                                           e.target_id,
                                                                           CASE WHEN p.sibling THEN p.root ELSE e.source_id END
                                                                    FROM paths p
                                                                             JOIN active_tag_edges e
                                                                                  ON e.tag_domain_id = domain AND
                                                                                     e.source_id = p.target AND
                                                                                     e.sibling = p.sibling)
            INSERT
            INTO active_tag_paths
            SELECT domain, sibling, root, target, origin
            FROM paths;
        END;
        $$;

        CREATE FUNCTION refresh_tag_edges(domain SMALLINT, kind BOOLEAN DEFAULT NULL, sources INTEGER[] DEFAULT NULL)
            RETURNS VOID
            LANGUAGE plpgsql AS
        $$
        DECLARE
            changed INTEGER[];
        BEGIN
            -- For direct edits, include other definitions with the same canonical
            -- source. Alias or membership changes can move either end of an edge.
            IF sources IS NOT NULL THEN
                SELECT array_agg(DISTINCT COALESCE(a.target_id, id))
                INTO sources
                FROM unnest(sources) id
                         LEFT JOIN active_tag_aliases a
                                   ON a.tag_domain_id = domain AND a.source_id = id;
            END IF;

            WITH raw(sibling, src, dst) AS (SELECT FALSE, child_id, parent_id
                                            FROM tag_parents
                                            WHERE tag_domain_id = domain
                                              AND kind IS NOT TRUE
                                            UNION ALL
                                            SELECT TRUE, older_id, younger_id
                                            FROM tag_siblings
                                            WHERE tag_domain_id = domain
                                              AND kind IS NOT FALSE),
                 canonical AS (SELECT DISTINCT sibling,
                                               COALESCE(a.target_id, src) AS src,
                                               COALESCE(b.target_id, dst) AS dst
                               FROM raw r
                                        LEFT JOIN active_tag_aliases a ON a.tag_domain_id = domain AND a.source_id = r.src
                                        LEFT JOIN active_tag_aliases b ON b.tag_domain_id = domain AND b.source_id = r.dst
                               WHERE sources IS NULL
                                  OR COALESCE(a.target_id, src) = ANY (sources)),
                 delta AS (
                     MERGE INTO active_tag_edges e USING canonical c
                         ON e.tag_domain_id = domain AND e.sibling = c.sibling AND e.source_id = c.src AND
                            e.target_id = c.dst
                         WHEN NOT MATCHED BY TARGET THEN INSERT VALUES (domain, c.sibling, c.src, c.dst)
                         WHEN NOT MATCHED BY SOURCE AND e.tag_domain_id = domain
                             AND (kind IS NULL OR e.sibling = kind) AND
                                                        (sources IS NULL OR e.source_id = ANY (sources)) THEN DELETE
                             RETURNING COALESCE(NEW.source_id, OLD.source_id) AS id)
            SELECT array_agg(DISTINCT id)
            INTO changed
            FROM delta;

            PERFORM refresh_tag_paths(domain, changed);
        END;
        $$;

        CREATE OR REPLACE FUNCTION validate_tag_relationships() RETURNS TRIGGER
            LANGUAGE plpgsql
            SET jit = off AS
        $$
        DECLARE
            changes TEXT;
            domains SMALLINT[];
            domain  SMALLINT;
            sources INTEGER[];
            sets    INTEGER[];
        BEGIN
            -- Read both sides of an UPDATE, including set moves and alias retargets.
            changes := CASE TG_OP
                           WHEN 'INSERT' THEN 'SELECT * FROM new_rows'
                           WHEN 'DELETE' THEN 'SELECT * FROM old_rows'
                           ELSE 'SELECT * FROM old_rows UNION ALL SELECT * FROM new_rows'
                END;

            IF TG_TABLE_NAME IN ('tag_relationship_sets', 'tag_relationship_set_domains') THEN
                EXECUTE format('SELECT array_agg(DISTINCT %I) FROM (%s) changes', TG_ARGV[0], changes) INTO domains;
            ELSE
                EXECUTE format(
                        'SELECT array_agg(DISTINCT relationship_set_id), array_agg(DISTINCT %I) FROM (%s) changes',
                        TG_ARGV[0], changes) INTO sets, sources;
                IF sets IS NULL THEN RETURN NULL; END IF;
            END IF;

            -- Shared subscriptions can change concurrently. Acquire before looking up
            -- membership and hold through commit so the following reads see the previous writer.
            PERFORM pg_advisory_xact_lock('tag_relationship_sets'::REGCLASS::OID::BIGINT);
            IF sets IS NOT NULL THEN
                SELECT array_agg(DISTINCT tag_domain_id)
                INTO domains
                FROM tag_domain_relationship_sets
                WHERE relationship_set_id = ANY (sets);
            END IF;

            FOR domain IN SELECT tag_domain_id
                          FROM tag_domains
                          WHERE tag_domain_id = ANY (domains)
                          ORDER BY tag_domain_id
                LOOP
                    IF TG_TABLE_NAME = 'tag_relationship_parents' THEN
                        PERFORM refresh_tag_edges(domain, FALSE, sources);
                    ELSIF TG_TABLE_NAME = 'tag_relationship_siblings' THEN
                        PERFORM refresh_tag_edges(domain, TRUE, sources);
                    ELSE
                        PERFORM refresh_tag_aliases(domain, sources);
                        PERFORM refresh_tag_edges(domain);
                    END IF;
                END LOOP;
            RETURN NULL;
        END;
        $$;

        -- Rebuild and validate the entire graph before enabling incremental maintenance.
        FOR domain_id IN SELECT tag_domain_id FROM tag_domains
            LOOP
                PERFORM refresh_tag_aliases(domain_id, NULL);
                PERFORM refresh_tag_edges(domain_id);
            END LOOP;

        CREATE TRIGGER refresh_relationships_insert
            AFTER INSERT
            ON tag_relationship_aliases
            REFERENCING NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('source_tag_id');

        CREATE TRIGGER refresh_relationships_update
            AFTER UPDATE
            ON tag_relationship_aliases
            REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('source_tag_id');

        CREATE TRIGGER refresh_relationships_delete
            AFTER DELETE
            ON tag_relationship_aliases
            REFERENCING OLD TABLE AS old_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('source_tag_id');

        CREATE TRIGGER refresh_relationships_insert
            AFTER INSERT
            ON tag_relationship_parents
            REFERENCING NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('child_tag_id');

        CREATE TRIGGER refresh_relationships_update
            AFTER UPDATE
            ON tag_relationship_parents
            REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('child_tag_id');

        CREATE TRIGGER refresh_relationships_delete
            AFTER DELETE
            ON tag_relationship_parents
            REFERENCING OLD TABLE AS old_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('child_tag_id');

        CREATE TRIGGER refresh_relationships_insert
            AFTER INSERT
            ON tag_relationship_siblings
            REFERENCING NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('older_id');

        CREATE TRIGGER refresh_relationships_update
            AFTER UPDATE
            ON tag_relationship_siblings
            REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('older_id');

        CREATE TRIGGER refresh_relationships_delete
            AFTER DELETE
            ON tag_relationship_siblings
            REFERENCING OLD TABLE AS old_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('older_id');

        CREATE TRIGGER refresh_relationships_insert
            AFTER INSERT
            ON tag_relationship_sets
            REFERENCING NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('owner_domain_id');

        CREATE TRIGGER refresh_relationships_update
            AFTER UPDATE
            ON tag_relationship_sets
            REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('owner_domain_id');

        CREATE TRIGGER refresh_relationships_delete
            AFTER DELETE
            ON tag_relationship_sets
            REFERENCING OLD TABLE AS old_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('owner_domain_id');

        CREATE TRIGGER refresh_relationships_insert
            AFTER INSERT
            ON tag_relationship_set_domains
            REFERENCING NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');

        CREATE TRIGGER refresh_relationships_update
            AFTER UPDATE
            ON tag_relationship_set_domains
            REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');

        CREATE TRIGGER refresh_relationships_delete
            AFTER DELETE
            ON tag_relationship_set_domains
            REFERENCING OLD TABLE AS old_rows
            FOR EACH STATEMENT
        EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');
    END;
$repair$;
