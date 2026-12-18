CREATE TABLE label_mappings (
    note_id integer,
    label_id integer
);

CREATE TABLE note_labels (
    label_id integer NOT NULL,
    label text
);

CREATE SEQUENCE note_labels_label_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE note_labels_label_id_seq OWNED BY note_labels.label_id;

CREATE TABLE notes (
    note_id integer NOT NULL,
    note text NOT NULL
);

CREATE SEQUENCE notes_note_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE notes_note_id_seq OWNED BY notes.note_id;

CREATE TABLE record_notes (
    record_id integer,
    note_id integer
);

ALTER TABLE ONLY note_labels ALTER COLUMN label_id SET DEFAULT nextval('note_labels_label_id_seq'::regclass);

ALTER TABLE ONLY notes ALTER COLUMN note_id SET DEFAULT nextval('notes_note_id_seq'::regclass);

SELECT pg_catalog.setval('note_labels_label_id_seq', 1, false);

SELECT pg_catalog.setval('notes_note_id_seq', 1, false);

ALTER TABLE ONLY label_mappings
    ADD CONSTRAINT label_mappings_note_id_label_id_key UNIQUE (note_id, label_id);

ALTER TABLE ONLY note_labels
    ADD CONSTRAINT note_labels_label_key UNIQUE (label);

ALTER TABLE ONLY note_labels
    ADD CONSTRAINT note_labels_pkey PRIMARY KEY (label_id);

ALTER TABLE ONLY notes
    ADD CONSTRAINT notes_note_key UNIQUE (note);

ALTER TABLE ONLY notes
    ADD CONSTRAINT notes_pkey PRIMARY KEY (note_id);

ALTER TABLE ONLY record_notes
    ADD CONSTRAINT record_notes_record_id_note_id_key UNIQUE (record_id, note_id);

CREATE INDEX idx_label_mappings_label_id ON label_mappings USING btree (label_id);

CREATE INDEX idx_label_mappings_note_id ON label_mappings USING btree (note_id);

CREATE INDEX idx_note_labels_label_trgm ON note_labels USING gin (label gin_trgm_ops);

CREATE INDEX idx_notes_note_trgm ON notes USING gin (note gin_trgm_ops);

CREATE INDEX idx_record_notes_note_id ON record_notes USING btree (note_id);

CREATE INDEX idx_record_notes_record_id ON record_notes USING btree (record_id);

ALTER TABLE ONLY label_mappings
    ADD CONSTRAINT label_mappings_label_id_fkey FOREIGN KEY (label_id) REFERENCES note_labels(label_id);

ALTER TABLE ONLY label_mappings
    ADD CONSTRAINT label_mappings_note_id_fkey FOREIGN KEY (note_id) REFERENCES notes(note_id);

ALTER TABLE ONLY record_notes
    ADD CONSTRAINT record_notes_note_id_fkey FOREIGN KEY (note_id) REFERENCES notes(note_id);

ALTER TABLE ONLY record_notes
    ADD CONSTRAINT record_notes_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);
