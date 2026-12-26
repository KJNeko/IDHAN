-- Some SQL functions reference tables created later in this migration.
SET LOCAL check_function_bodies = false;

CREATE TABLE records (
    record_id integer NOT NULL,
    sha256 bytea NOT NULL,
    creation_time timestamp without time zone DEFAULT now() NOT NULL,
    CONSTRAINT records_sha256_check CHECK ((length(sha256) = 32))
);

CREATE SEQUENCE records_record_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE records_record_id_seq OWNED BY records.record_id;

ALTER TABLE ONLY records ALTER COLUMN record_id SET DEFAULT nextval('records_record_id_seq'::regclass);

SELECT pg_catalog.setval('records_record_id_seq', 1, false);

ALTER TABLE ONLY records
    ADD CONSTRAINT records_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY records
    ADD CONSTRAINT records_sha256_key UNIQUE (sha256);

CREATE INDEX records_creation_time_record_id_idx ON records USING btree (creation_time, record_id);
