CREATE FUNCTION casefold_namespace() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN new.namespace_text = fold_tag_text(new.namespace_text); RETURN new; END; $$;

CREATE FUNCTION casefold_subtag() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN new.subtag_text = fold_tag_text(new.subtag_text); RETURN new; END; $$;

CREATE FUNCTION concat_tag(namespace_text text, subtag_text text) RETURNS text
    LANGUAGE sql IMMUTABLE
    AS $$ SELECT CASE WHEN namespace_text = '' THEN subtag_text ELSE namespace_text || ':' || subtag_text END; $$;

CREATE FUNCTION createbatchtags(namespaces text[], subtags text[]) RETURNS TABLE(tag_id integer, namespace_text text, subtag_text text)
    LANGUAGE plpgsql
    AS $$ # variable_conflict use_column BEGIN IF ARRAY_LENGTH(namespaces, 1) != ARRAY_LENGTH(subtags, 1) THEN RAISE EXCEPTION 'Arrays must have the same length. Namespaces: %, Subtags: %', ARRAY_LENGTH(namespaces, 1), ARRAY_LENGTH(subtags, 1); END IF; INSERT INTO tag_namespaces (namespace_text) SELECT DISTINCT fold_tag_text(n.name) FROM unnest(namespaces) AS n(name) WHERE NOT EXISTS (SELECT 1 FROM tag_namespaces ns WHERE ns.namespace_text = fold_tag_text(n.name)) ORDER BY 1 ON CONFLICT (namespace_text) DO NOTHING; RETURN QUERY WITH folded AS (SELECT t.ord, ns.namespace_id, ns.namespace_text, fold_tag_text(t.subtag_text) AS subtag_text FROM unnest(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord) JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)), requested AS (SELECT DISTINCT namespace_id, subtag_text FROM folded), existing AS (SELECT tag_id, namespace_id, subtag_text FROM tags JOIN requested USING (namespace_id, subtag_text)), saved AS ( INSERT INTO tags (namespace_id, subtag_text) SELECT r.namespace_id, r.subtag_text FROM requested r WHERE NOT EXISTS (SELECT 1 FROM existing e WHERE e.namespace_id = r.namespace_id AND e.subtag_text = r.subtag_text) ORDER BY r.namespace_id, r.subtag_text ON CONFLICT (namespace_id, subtag_text) DO SELECT RETURNING tags.tag_id, tags.namespace_id, tags.subtag_text), resolved AS (SELECT tag_id, namespace_id, subtag_text FROM existing UNION ALL SELECT tag_id, namespace_id, subtag_text FROM saved) SELECT resolved.tag_id, folded.namespace_text, folded.subtag_text FROM folded JOIN resolved USING (namespace_id, subtag_text) ORDER BY folded.ord; END; $$;

CREATE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)', 'tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id); INSERT INTO tag_relationship_sets (name, scope, owner_domain_id) VALUES ('domain:' || NEW.tag_domain_id, 'local', NEW.tag_domain_id); RETURN NEW; END; $$;

CREATE FUNCTION fold_tag_text(input text) RETURNS text
    LANGUAGE sql IMMUTABLE STRICT PARALLEL SAFE
    AS $$ SELECT NORMALIZE(CASEFOLD(NORMALIZE(input, NFC) COLLATE pg_unicode_fast), NFC); $$;

CREATE FUNCTION tag_text(tag_id_i integer) RETURNS text
    LANGUAGE sql IMMUTABLE
    AS $$ SELECT tag_text(namespace_id, subtag_text) FROM tags WHERE tag_id = tag_id_i; $$;

CREATE FUNCTION tag_text(namespace_id_i integer, subtag_text_i text) RETURNS text
    LANGUAGE sql IMMUTABLE
    SET search_path TO 'idhan', 'public'
    AS $$ SELECT concat_tag( COALESCE((SELECT namespace_text FROM tag_namespaces WHERE namespace_id = namespace_id_i), ''), subtag_text_i ); $$;

CREATE TABLE tag_relationship_set_domains (
    relationship_set_id integer NOT NULL,
    tag_domain_id smallint NOT NULL,
    scope text GENERATED ALWAYS AS ('shared'::text) STORED
);

CREATE TABLE tag_relationship_sets (
    relationship_set_id integer NOT NULL,
    name text NOT NULL,
    scope text NOT NULL,
    owner_domain_id smallint,
    CONSTRAINT tag_relationship_sets_check CHECK (((scope = 'local'::text) = (owner_domain_id IS NOT NULL))),
    CONSTRAINT tag_relationship_sets_scope_check CHECK ((scope = ANY (ARRAY['local'::text, 'shared'::text])))
);

CREATE VIEW tag_domain_relationship_sets AS
 SELECT tag_relationship_sets.owner_domain_id AS tag_domain_id,
    tag_relationship_sets.relationship_set_id
   FROM tag_relationship_sets
  WHERE (tag_relationship_sets.scope = 'local'::text)
UNION ALL
 SELECT tag_relationship_set_domains.tag_domain_id,
    tag_relationship_set_domains.relationship_set_id
   FROM tag_relationship_set_domains;

CREATE TABLE tag_relationship_aliases (
    relationship_set_id integer NOT NULL,
    source_tag_id integer NOT NULL,
    target_tag_id integer NOT NULL,
    CONSTRAINT tag_relationship_aliases_check CHECK ((source_tag_id <> target_tag_id))
);

CREATE VIEW tag_aliases AS
 SELECT DISTINCT d.tag_domain_id,
    a.source_tag_id AS aliased_id,
    a.target_tag_id AS alias_id
   FROM (tag_domain_relationship_sets d
     JOIN tag_relationship_aliases a USING (relationship_set_id));

CREATE TABLE tag_displays (
    tag_id integer NOT NULL,
    display_text text NOT NULL
);

CREATE TABLE tag_domains (
    tag_domain_id smallint NOT NULL,
    domain_name text NOT NULL
);

CREATE SEQUENCE tag_domains_tag_domain_id_seq
    AS smallint
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE tag_domains_tag_domain_id_seq OWNED BY tag_domains.tag_domain_id;

CREATE TABLE tag_mappings (
    record_id integer NOT NULL,
    tag_id integer NOT NULL,
    tag_domain_id smallint NOT NULL
)
PARTITION BY LIST (tag_domain_id);

CREATE TABLE tag_mappings_domain_1 (
    record_id integer CONSTRAINT tag_mappings_record_id_not_null NOT NULL,
    tag_id integer CONSTRAINT tag_mappings_tag_id_not_null NOT NULL,
    tag_domain_id smallint CONSTRAINT tag_mappings_tag_domain_id_not_null NOT NULL
);

CREATE TABLE tag_namespaces (
    namespace_id integer NOT NULL,
    namespace_text text NOT NULL
);

CREATE SEQUENCE tag_namespaces_namespace_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE tag_namespaces_namespace_id_seq OWNED BY tag_namespaces.namespace_id;

CREATE TABLE tag_relationship_parents (
    relationship_set_id integer NOT NULL,
    child_tag_id integer NOT NULL,
    parent_tag_id integer NOT NULL,
    CONSTRAINT tag_relationship_parents_check CHECK ((child_tag_id <> parent_tag_id))
);

CREATE VIEW tag_parents AS
 SELECT DISTINCT d.tag_domain_id,
    p.child_tag_id AS child_id,
    p.parent_tag_id AS parent_id
   FROM (tag_domain_relationship_sets d
     JOIN tag_relationship_parents p USING (relationship_set_id));

ALTER TABLE tag_relationship_sets ALTER COLUMN relationship_set_id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME tag_relationship_sets_relationship_set_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);

CREATE TABLE tag_relationship_siblings (
    relationship_set_id integer NOT NULL,
    older_id integer NOT NULL,
    younger_id integer NOT NULL,
    CONSTRAINT tag_relationship_siblings_check CHECK ((older_id <> younger_id))
);

CREATE VIEW tag_siblings AS
 SELECT DISTINCT d.tag_domain_id,
    s.older_id,
    s.younger_id
   FROM (tag_domain_relationship_sets d
     JOIN tag_relationship_siblings s USING (relationship_set_id));

CREATE TABLE tags (
    tag_id integer NOT NULL,
    namespace_id integer,
    tag_text text GENERATED ALWAYS AS (tag_text(namespace_id, subtag_text)) STORED,
    subtag_text text NOT NULL
);

CREATE SEQUENCE tags_tag_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE tags_tag_id_seq OWNED BY tags.tag_id;

ALTER TABLE ONLY tag_mappings ATTACH PARTITION tag_mappings_domain_1 FOR VALUES IN ('1');

ALTER TABLE ONLY tag_domains ALTER COLUMN tag_domain_id SET DEFAULT nextval('tag_domains_tag_domain_id_seq'::regclass);

ALTER TABLE ONLY tag_namespaces ALTER COLUMN namespace_id SET DEFAULT nextval('tag_namespaces_namespace_id_seq'::regclass);

ALTER TABLE ONLY tags ALTER COLUMN tag_id SET DEFAULT nextval('tags_tag_id_seq'::regclass);

INSERT INTO tag_domains VALUES (1, 'default');

INSERT INTO tag_relationship_sets OVERRIDING SYSTEM VALUE VALUES (1, 'domain:1', 'local', 1);

SELECT pg_catalog.setval('tag_domains_tag_domain_id_seq', 1, true);

SELECT pg_catalog.setval('tag_namespaces_namespace_id_seq', 1, false);

SELECT pg_catalog.setval('tag_relationship_sets_relationship_set_id_seq', 1, true);

SELECT pg_catalog.setval('tags_tag_id_seq', 1, false);

ALTER TABLE ONLY tag_displays
    ADD CONSTRAINT tag_displays_pkey PRIMARY KEY (tag_id);

ALTER TABLE ONLY tag_domains
    ADD CONSTRAINT tag_domains_domain_name_key UNIQUE (domain_name);

ALTER TABLE ONLY tag_domains
    ADD CONSTRAINT tag_domains_pkey PRIMARY KEY (tag_domain_id);

ALTER TABLE ONLY tag_mappings
    ADD CONSTRAINT tag_mappings_pkey PRIMARY KEY (record_id, tag_id, tag_domain_id);

ALTER TABLE ONLY tag_mappings_domain_1
    ADD CONSTRAINT tag_mappings_domain_1_pkey PRIMARY KEY (record_id, tag_id, tag_domain_id);

ALTER TABLE ONLY tag_namespaces
    ADD CONSTRAINT tag_namespaces_namespace_text_key UNIQUE (namespace_text);

ALTER TABLE ONLY tag_namespaces
    ADD CONSTRAINT tag_namespaces_pkey PRIMARY KEY (namespace_id);

ALTER TABLE ONLY tag_relationship_aliases
    ADD CONSTRAINT tag_relationship_aliases_pkey PRIMARY KEY (relationship_set_id, source_tag_id);

ALTER TABLE ONLY tag_relationship_parents
    ADD CONSTRAINT tag_relationship_parents_pkey PRIMARY KEY (relationship_set_id, child_tag_id, parent_tag_id);

ALTER TABLE ONLY tag_relationship_set_domains
    ADD CONSTRAINT tag_relationship_set_domains_pkey PRIMARY KEY (relationship_set_id, tag_domain_id);

ALTER TABLE ONLY tag_relationship_sets
    ADD CONSTRAINT tag_relationship_sets_name_key UNIQUE (name);

ALTER TABLE ONLY tag_relationship_sets
    ADD CONSTRAINT tag_relationship_sets_owner_domain_id_key UNIQUE (owner_domain_id);

ALTER TABLE ONLY tag_relationship_sets
    ADD CONSTRAINT tag_relationship_sets_pkey PRIMARY KEY (relationship_set_id);

ALTER TABLE ONLY tag_relationship_sets
    ADD CONSTRAINT tag_relationship_sets_relationship_set_id_scope_key UNIQUE (relationship_set_id, scope);

ALTER TABLE ONLY tag_relationship_siblings
    ADD CONSTRAINT tag_relationship_siblings_pkey PRIMARY KEY (relationship_set_id, older_id, younger_id);

ALTER TABLE ONLY tags
    ADD CONSTRAINT tags_namespace_id_subtag_text_key UNIQUE (namespace_id, subtag_text);

ALTER TABLE ONLY tags
    ADD CONSTRAINT tags_pkey PRIMARY KEY (tag_id);

CREATE INDEX tag_mappings_by_tag ON ONLY tag_mappings USING btree (tag_id, record_id) INCLUDE (tag_domain_id);

CREATE INDEX tag_mappings_domain_1_tag_id_record_id_tag_domain_id_idx ON tag_mappings_domain_1 USING btree (tag_id, record_id) INCLUDE (tag_domain_id);

CREATE INDEX tag_relationship_aliases_relationship_set_id_target_tag_id_idx ON tag_relationship_aliases USING btree (relationship_set_id, target_tag_id);

CREATE INDEX tag_relationship_parents_relationship_set_id_parent_tag_id_idx ON tag_relationship_parents USING btree (relationship_set_id, parent_tag_id);

CREATE INDEX tag_relationship_siblings_relationship_set_id_younger_id_idx ON tag_relationship_siblings USING btree (relationship_set_id, younger_id);

CREATE INDEX tags_tag_text_hash ON tags USING hash (tag_text);

CREATE INDEX tags_tag_text_idx ON tags USING gin (tag_text gin_trgm_ops);

ALTER INDEX tag_mappings_pkey ATTACH PARTITION tag_mappings_domain_1_pkey;

ALTER INDEX tag_mappings_by_tag ATTACH PARTITION tag_mappings_domain_1_tag_id_record_id_tag_domain_id_idx;

CREATE TRIGGER tag_namespaces_before_insert BEFORE INSERT OR UPDATE OF namespace_text ON tag_namespaces FOR EACH ROW EXECUTE FUNCTION casefold_namespace();

CREATE TRIGGER tag_subtags_before_insert BEFORE INSERT OR UPDATE OF subtag_text ON tags FOR EACH ROW EXECUTE FUNCTION casefold_subtag();

CREATE TRIGGER trg_create_tag_domain_partitions AFTER INSERT ON tag_domains FOR EACH ROW EXECUTE FUNCTION createtagdomainpartitions();

ALTER TABLE ONLY tag_displays
    ADD CONSTRAINT tag_displays_tag_id_fkey FOREIGN KEY (tag_id) REFERENCES tags(tag_id);

ALTER TABLE tag_mappings
    ADD CONSTRAINT tag_mappings_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE tag_mappings
    ADD CONSTRAINT tag_mappings_tag_domain_id_fkey FOREIGN KEY (tag_domain_id) REFERENCES tag_domains(tag_domain_id) ON DELETE CASCADE;

ALTER TABLE tag_mappings
    ADD CONSTRAINT tag_mappings_tag_id_fkey FOREIGN KEY (tag_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_aliases
    ADD CONSTRAINT tag_relationship_aliases_relationship_set_id_fkey FOREIGN KEY (relationship_set_id) REFERENCES tag_relationship_sets(relationship_set_id) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_aliases
    ADD CONSTRAINT tag_relationship_aliases_source_tag_id_fkey FOREIGN KEY (source_tag_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_aliases
    ADD CONSTRAINT tag_relationship_aliases_target_tag_id_fkey FOREIGN KEY (target_tag_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_parents
    ADD CONSTRAINT tag_relationship_parents_child_tag_id_fkey FOREIGN KEY (child_tag_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_parents
    ADD CONSTRAINT tag_relationship_parents_parent_tag_id_fkey FOREIGN KEY (parent_tag_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_parents
    ADD CONSTRAINT tag_relationship_parents_relationship_set_id_fkey FOREIGN KEY (relationship_set_id) REFERENCES tag_relationship_sets(relationship_set_id) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_set_domains
    ADD CONSTRAINT tag_relationship_set_domains_relationship_set_id_scope_fkey FOREIGN KEY (relationship_set_id, scope) REFERENCES tag_relationship_sets(relationship_set_id, scope) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_set_domains
    ADD CONSTRAINT tag_relationship_set_domains_tag_domain_id_fkey FOREIGN KEY (tag_domain_id) REFERENCES tag_domains(tag_domain_id) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_sets
    ADD CONSTRAINT tag_relationship_sets_owner_domain_id_fkey FOREIGN KEY (owner_domain_id) REFERENCES tag_domains(tag_domain_id) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_siblings
    ADD CONSTRAINT tag_relationship_siblings_older_id_fkey FOREIGN KEY (older_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tag_relationship_siblings
    ADD CONSTRAINT tag_relationship_siblings_relationship_set_id_fkey FOREIGN KEY (relationship_set_id) REFERENCES tag_relationship_sets(relationship_set_id) ON DELETE CASCADE;

ALTER TABLE ONLY tag_relationship_siblings
    ADD CONSTRAINT tag_relationship_siblings_younger_id_fkey FOREIGN KEY (younger_id) REFERENCES tags(tag_id);

ALTER TABLE ONLY tags
    ADD CONSTRAINT tags_namespace_id_fkey FOREIGN KEY (namespace_id) REFERENCES tag_namespaces(namespace_id);
