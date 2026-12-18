CREATE TABLE archive_map (
    archive_id integer NOT NULL,
    record_id integer NOT NULL,
    path text NOT NULL
);

CREATE TABLE archive_metadata (
    record_id integer NOT NULL,
    archive_id integer NOT NULL,
    password_bytes bytea,
    encrypted boolean DEFAULT false NOT NULL
);

CREATE TABLE archives (
    archive_id integer NOT NULL
);

CREATE SEQUENCE archives_archive_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE archives_archive_id_seq OWNED BY archives.archive_id;

ALTER TABLE ONLY archives ALTER COLUMN archive_id SET DEFAULT nextval('archives_archive_id_seq'::regclass);

SELECT pg_catalog.setval('archives_archive_id_seq', 1, false);

ALTER TABLE ONLY archive_map
    ADD CONSTRAINT archive_map_archive_id_path_key UNIQUE (archive_id, path);

ALTER TABLE ONLY archive_metadata
    ADD CONSTRAINT archive_metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY archives
    ADD CONSTRAINT archives_pkey PRIMARY KEY (archive_id);

CREATE INDEX archive_map_record_id_idx ON archive_map USING btree (record_id);

ALTER TABLE ONLY archive_map
    ADD CONSTRAINT archive_map_archive_id_fkey FOREIGN KEY (archive_id) REFERENCES archives(archive_id);

ALTER TABLE ONLY archive_map
    ADD CONSTRAINT archive_map_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY archive_metadata
    ADD CONSTRAINT archive_metadata_archive_id_fkey FOREIGN KEY (archive_id) REFERENCES archives(archive_id);

ALTER TABLE ONLY archive_metadata
    ADD CONSTRAINT archive_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);
