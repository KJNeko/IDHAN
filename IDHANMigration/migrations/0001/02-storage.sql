CREATE FUNCTION func_file_info_cluster_usage() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN IF tg_op = 'INSERT' THEN UPDATE file_clusters fc SET size_used = fc.size_used + agg.total_size, file_count = fc.file_count + agg.total_count FROM (SELECT cluster_id, SUM(size) AS total_size, COUNT(*) AS total_count FROM new_rows WHERE cluster_id IS NOT NULL GROUP BY cluster_id) agg WHERE fc.cluster_id = agg.cluster_id; ELSIF tg_op = 'DELETE' THEN UPDATE file_clusters fc SET size_used = fc.size_used - agg.total_size, file_count = fc.file_count - agg.total_count FROM (SELECT cluster_id, SUM(size) AS total_size, COUNT(*) AS total_count FROM old_rows WHERE cluster_id IS NOT NULL GROUP BY cluster_id) agg WHERE fc.cluster_id = agg.cluster_id; ELSE IF NOT EXISTS (SELECT 1 FROM old_rows o JOIN new_rows n USING (record_id) WHERE o.size IS DISTINCT FROM n.size OR o.cluster_id IS DISTINCT FROM n.cluster_id) THEN RETURN NULL; END IF; UPDATE file_clusters fc SET size_used = fc.size_used + d.size_delta, file_count = fc.file_count + d.count_delta FROM (SELECT cluster_id, SUM(size_delta) AS size_delta, SUM(count_delta) AS count_delta FROM (SELECT cluster_id, -size AS size_delta, -1 AS count_delta FROM old_rows WHERE cluster_id IS NOT NULL UNION ALL SELECT cluster_id, size, 1 FROM new_rows WHERE cluster_id IS NOT NULL) changes GROUP BY cluster_id) d WHERE fc.cluster_id = d.cluster_id AND (d.size_delta <> 0 OR d.count_delta <> 0); END IF; RETURN NULL; END; $$;

CREATE TABLE file_clusters (
    cluster_id smallint NOT NULL,
    ratio_number smallint DEFAULT 1 NOT NULL,
    size_used bigint DEFAULT 0 NOT NULL,
    size_limit bigint DEFAULT 0 NOT NULL,
    file_count integer DEFAULT 0 NOT NULL,
    read_only boolean DEFAULT true NOT NULL,
    cluster_name text,
    folder_path text NOT NULL,
    cluster_uuid uuid DEFAULT gen_random_uuid() NOT NULL
);

CREATE SEQUENCE file_clusters_cluster_id_seq
    AS smallint
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE file_clusters_cluster_id_seq OWNED BY file_clusters.cluster_id;

CREATE TABLE file_info (
    size bigint CONSTRAINT file_info_reorder_size_not_null NOT NULL,
    cluster_store_time timestamp without time zone,
    cluster_delete_time timestamp without time zone,
    file_mtime timestamp without time zone,
    file_ctime timestamp without time zone,
    record_id integer CONSTRAINT file_info_reorder_record_id_not_null NOT NULL,
    mime_id smallint,
    cluster_id smallint,
    extension text,
    CONSTRAINT file_info_reorder_check CHECK (((mime_id IS NOT NULL) OR (extension IS NOT NULL))),
    CONSTRAINT file_info_reorder_size_check CHECK ((size >= 0))
);

CREATE TABLE mime (
    mime_id smallint NOT NULL,
    name text NOT NULL,
    best_extension text NOT NULL
);

CREATE SEQUENCE mime_mime_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE mime_mime_id_seq OWNED BY mime.mime_id;

CREATE VIEW missing_files AS
 SELECT record_id
   FROM file_info
  WHERE ((cluster_id IS NULL) AND (cluster_delete_time IS NULL));

ALTER TABLE ONLY file_clusters ALTER COLUMN cluster_id SET DEFAULT nextval('file_clusters_cluster_id_seq'::regclass);

ALTER TABLE ONLY mime ALTER COLUMN mime_id SET DEFAULT nextval('mime_mime_id_seq'::regclass);

INSERT INTO mime VALUES (1, 'unknown/unknown', '');
INSERT INTO mime VALUES (1000, 'image/jpeg', 'jpg');
INSERT INTO mime VALUES (1001, 'image/png', 'png');
INSERT INTO mime VALUES (1002, 'image/webp', 'webp');
INSERT INTO mime VALUES (1003, 'image/avif', 'avif');
INSERT INTO mime VALUES (1004, 'image/tiff', 'tiff');
INSERT INTO mime VALUES (2000, 'video/mp4', 'mp4');
INSERT INTO mime VALUES (2001, 'video/mpeg', 'mpeg');
INSERT INTO mime VALUES (2002, 'video/webm', 'webm');
INSERT INTO mime VALUES (2003, 'video/quicktime', 'mov');
INSERT INTO mime VALUES (3000, 'image/gif', 'gif');
INSERT INTO mime VALUES (3001, 'image/apng', 'png');
INSERT INTO mime VALUES (5000, 'application/zip', 'zip');
INSERT INTO mime VALUES (5001, 'application/zip', 'cbz');
INSERT INTO mime VALUES (5002, 'application/zip', 'zip');
INSERT INTO mime VALUES (6000, 'application/psd', 'psd');
INSERT INTO mime VALUES (6001, 'application/x-clip-studio', 'clip');

SELECT pg_catalog.setval('file_clusters_cluster_id_seq', 1, false);

SELECT pg_catalog.setval('mime_mime_id_seq', 10000, true);

ALTER TABLE ONLY file_clusters
    ADD CONSTRAINT file_clusters_cluster_name_key UNIQUE (cluster_name);

ALTER TABLE ONLY file_clusters
    ADD CONSTRAINT file_clusters_cluster_uuid_key UNIQUE (cluster_uuid);

ALTER TABLE ONLY file_clusters
    ADD CONSTRAINT file_clusters_folder_path_key UNIQUE (folder_path);

ALTER TABLE ONLY file_clusters
    ADD CONSTRAINT file_clusters_pkey PRIMARY KEY (cluster_id);

ALTER TABLE ONLY file_info
    ADD CONSTRAINT file_info_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY mime
    ADD CONSTRAINT mime_pkey PRIMARY KEY (mime_id);

CREATE INDEX file_info_cluster_store_time_record_id_idx ON file_info USING btree (cluster_store_time, record_id);

CREATE INDEX file_info_file_ctime_record_id_idx ON file_info USING btree (file_ctime, record_id) WHERE (file_ctime IS NOT NULL);

CREATE INDEX file_info_file_mtime_record_id_idx ON file_info USING btree (file_mtime, record_id) WHERE (file_mtime IS NOT NULL);

CREATE INDEX file_info_mime_id_record_id_idx ON file_info USING btree (mime_id, record_id);

CREATE INDEX file_info_size_record_id_idx ON file_info USING btree (size, record_id);

CREATE TRIGGER trg_file_info_cluster_usage_delete AFTER DELETE ON file_info REFERENCING OLD TABLE AS old_rows FOR EACH STATEMENT EXECUTE FUNCTION func_file_info_cluster_usage();

CREATE TRIGGER trg_file_info_cluster_usage_insert AFTER INSERT ON file_info REFERENCING NEW TABLE AS new_rows FOR EACH STATEMENT EXECUTE FUNCTION func_file_info_cluster_usage();

CREATE TRIGGER trg_file_info_cluster_usage_update AFTER UPDATE ON file_info REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows FOR EACH STATEMENT EXECUTE FUNCTION func_file_info_cluster_usage();

ALTER TABLE ONLY file_info
    ADD CONSTRAINT file_info_cluster_id_fkey FOREIGN KEY (cluster_id) REFERENCES file_clusters(cluster_id);

ALTER TABLE ONLY file_info
    ADD CONSTRAINT file_info_mime_id_fkey FOREIGN KEY (mime_id) REFERENCES mime(mime_id) ON UPDATE CASCADE;

ALTER TABLE ONLY file_info
    ADD CONSTRAINT file_info_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);
