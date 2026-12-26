CREATE FUNCTION create_embedding_model_table() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN EXECUTE format( 'CREATE TABLE IF NOT EXISTS embeddings_%s ( record_id INTEGER PRIMARY KEY REFERENCES records (record_id) ON DELETE CASCADE, embedding halfvec(%s) NOT NULL )', new.model_id, new.model_dimensions); IF new.model_dimensions <= 4000 THEN EXECUTE format( 'CREATE INDEX IF NOT EXISTS embeddings_%s_hnsw ON embeddings_%s USING hnsw (embedding halfvec_cosine_ops)', new.model_id, new.model_id); ELSE RAISE WARNING 'embedding model % has % dimensions, above pgvector''s HNSW limit of 4000; searches over it will be unindexed', new.model_name, new.model_dimensions; END IF; RETURN new; END; $$;

CREATE FUNCTION drop_embedding_model_table() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN EXECUTE format('DROP TABLE IF EXISTS embeddings_%s', old.model_id); RETURN old; END; $$;

CREATE TABLE embedding_models (
    model_id integer NOT NULL,
    model_name text NOT NULL,
    model_dimensions integer NOT NULL,
    created_time timestamp without time zone DEFAULT now() NOT NULL,
    CONSTRAINT embedding_models_model_dimensions_check CHECK (((model_dimensions > 0) AND (model_dimensions <= 16000)))
);

CREATE SEQUENCE embedding_models_model_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE embedding_models_model_id_seq OWNED BY embedding_models.model_id;

ALTER TABLE ONLY embedding_models ALTER COLUMN model_id SET DEFAULT nextval('embedding_models_model_id_seq'::regclass);

SELECT pg_catalog.setval('embedding_models_model_id_seq', 1, false);

ALTER TABLE ONLY embedding_models
    ADD CONSTRAINT embedding_models_model_name_key UNIQUE (model_name);

ALTER TABLE ONLY embedding_models
    ADD CONSTRAINT embedding_models_pkey PRIMARY KEY (model_id);

CREATE TRIGGER trg_create_embedding_model_table AFTER INSERT ON embedding_models FOR EACH ROW EXECUTE FUNCTION create_embedding_model_table();

CREATE TRIGGER trg_drop_embedding_model_table AFTER DELETE ON embedding_models FOR EACH ROW EXECUTE FUNCTION drop_embedding_model_table();
