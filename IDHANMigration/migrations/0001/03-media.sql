CREATE TABLE animation_metadata (
    record_id integer NOT NULL,
    width integer NOT NULL,
    height integer NOT NULL,
    frame_count integer NOT NULL,
    duration double precision NOT NULL,
    loops boolean NOT NULL
);

CREATE TABLE audio_metadata (
    record_id integer NOT NULL,
    duration double precision NOT NULL,
    bitrate integer NOT NULL,
    channels smallint NOT NULL,
    sample_rate integer NOT NULL
);

CREATE TABLE image_metadata (
    record_id integer NOT NULL,
    width integer NOT NULL,
    height integer NOT NULL,
    channels smallint NOT NULL,
    phash bit(64),
    has_exif boolean,
    has_gps boolean,
    has_xmp boolean,
    has_iptc boolean,
    has_icc_profile boolean,
    lossless boolean,
    quality smallint,
    subsampling smallint,
    progressive boolean,
    comment text
);

CREATE TABLE image_project_metadata (
    record_id integer NOT NULL,
    width integer NOT NULL,
    height integer NOT NULL,
    channels smallint NOT NULL,
    layers smallint NOT NULL
);

CREATE TABLE metadata (
    record_id integer NOT NULL,
    simple_mime_type smallint NOT NULL,
    "json" json
);

CREATE TABLE video_metadata (
    record_id integer NOT NULL,
    duration double precision NOT NULL,
    framerate double precision NOT NULL,
    width integer NOT NULL,
    height integer NOT NULL,
    bitrate integer NOT NULL,
    has_audio boolean NOT NULL
);

ALTER TABLE ONLY animation_metadata
    ADD CONSTRAINT animation_metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY audio_metadata
    ADD CONSTRAINT audio_metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY image_metadata
    ADD CONSTRAINT image_metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY image_project_metadata
    ADD CONSTRAINT image_project_metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY metadata
    ADD CONSTRAINT metadata_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY video_metadata
    ADD CONSTRAINT video_metadata_pkey PRIMARY KEY (record_id);

CREATE INDEX image_metadata_phash_idx ON image_metadata USING btree (phash) WHERE (phash IS NOT NULL);

CREATE INDEX video_metadata_duration_record_id_idx ON video_metadata USING btree (duration, record_id);

CREATE INDEX video_metadata_framerate_record_id_idx ON video_metadata USING btree (framerate, record_id);

CREATE INDEX video_metadata_has_audio_record_id_idx ON video_metadata USING btree (has_audio, record_id);

ALTER TABLE ONLY animation_metadata
    ADD CONSTRAINT animation_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY audio_metadata
    ADD CONSTRAINT audio_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY image_metadata
    ADD CONSTRAINT image_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY image_project_metadata
    ADD CONSTRAINT image_project_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY metadata
    ADD CONSTRAINT metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY video_metadata
    ADD CONSTRAINT video_metadata_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);
