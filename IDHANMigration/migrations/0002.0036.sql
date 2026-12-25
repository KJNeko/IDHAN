CREATE TABLE file_annotations
(
    record_id  BIGINT  NOT NULL REFERENCES records (record_id) ON DELETE CASCADE,
    url_id     INTEGER REFERENCES urls (url_id) ON DELETE SET NULL,
    top_left_x INTEGER NOT NULL,
    top_left_y INTEGER NOT NULL,
    width      INTEGER NOT NULL,
    height     INTEGER NOT NULL,
    text       TEXT    NOT NULL
);

CREATE INDEX ON file_annotations (record_id, url_id);
CREATE INDEX ON file_annotations (url_id);
