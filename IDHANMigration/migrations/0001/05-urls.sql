CREATE TYPE urltype AS ENUM (
    'file',
    'post',
    'gallery',
    'unknown'
);

CREATE TABLE url_mappings (
    record_id integer NOT NULL,
    url_id integer NOT NULL
);

CREATE TABLE url_times (
    url_id integer NOT NULL,
    source_time timestamp without time zone NOT NULL
);

CREATE VIEW record_modified_times AS
 SELECT fi.record_id,
    LEAST(fi.file_mtime, url_time.source_time) AS modified_time
   FROM (file_info fi
     LEFT JOIN LATERAL ( SELECT min(ut.source_time) AS source_time
           FROM (url_mappings um
             JOIN url_times ut USING (url_id))
          WHERE (um.record_id = fi.record_id)) url_time ON (true));

CREATE TABLE url_domains (
    url_domain_id integer NOT NULL,
    url_domain text NOT NULL
);

CREATE SEQUENCE url_domains_url_domain_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE url_domains_url_domain_id_seq OWNED BY url_domains.url_domain_id;

CREATE TABLE url_post_times (
    url_id integer NOT NULL,
    posted_at timestamp without time zone NOT NULL
);

CREATE TABLE urls (
    url_id integer NOT NULL,
    url text NOT NULL,
    url_domain_id integer NOT NULL,
    url_type urltype DEFAULT 'unknown'::urltype NOT NULL
);

CREATE SEQUENCE urls_url_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE urls_url_id_seq OWNED BY urls.url_id;

ALTER TABLE ONLY url_domains ALTER COLUMN url_domain_id SET DEFAULT nextval('url_domains_url_domain_id_seq'::regclass);

ALTER TABLE ONLY urls ALTER COLUMN url_id SET DEFAULT nextval('urls_url_id_seq'::regclass);

SELECT pg_catalog.setval('url_domains_url_domain_id_seq', 1, false);

SELECT pg_catalog.setval('urls_url_id_seq', 1, false);

ALTER TABLE ONLY url_domains
    ADD CONSTRAINT url_domains_pkey PRIMARY KEY (url_domain_id);

ALTER TABLE ONLY url_domains
    ADD CONSTRAINT url_domains_url_domain_key UNIQUE (url_domain);

ALTER TABLE ONLY url_mappings
    ADD CONSTRAINT url_mappings_pkey PRIMARY KEY (record_id, url_id);

ALTER TABLE ONLY url_post_times
    ADD CONSTRAINT url_post_times_pkey PRIMARY KEY (url_id);

ALTER TABLE ONLY url_times
    ADD CONSTRAINT url_times_pkey PRIMARY KEY (url_id);

ALTER TABLE ONLY urls
    ADD CONSTRAINT urls_pkey PRIMARY KEY (url_id);

ALTER TABLE ONLY urls
    ADD CONSTRAINT urls_url_key UNIQUE (url);

CREATE INDEX url_mappings_url_record_idx ON url_mappings USING btree (url_id, record_id);

CREATE INDEX urls_url_pattern_idx ON urls USING btree (url text_pattern_ops);

CREATE INDEX urls_url_trigram_idx ON urls USING gin (url gin_trgm_ops);

ALTER TABLE ONLY url_mappings
    ADD CONSTRAINT url_mappings_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY url_mappings
    ADD CONSTRAINT url_mappings_url_id_fkey FOREIGN KEY (url_id) REFERENCES urls(url_id) ON DELETE CASCADE;

ALTER TABLE ONLY url_post_times
    ADD CONSTRAINT url_post_times_url_id_fkey FOREIGN KEY (url_id) REFERENCES urls(url_id) ON DELETE CASCADE;

ALTER TABLE ONLY url_times
    ADD CONSTRAINT url_times_url_id_fkey FOREIGN KEY (url_id) REFERENCES urls(url_id) ON DELETE CASCADE;

ALTER TABLE ONLY urls
    ADD CONSTRAINT urls_url_domain_id_fkey FOREIGN KEY (url_domain_id) REFERENCES url_domains(url_domain_id);
