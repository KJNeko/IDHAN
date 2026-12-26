-- Support literal autocomplete prefixes (^@) with and without a namespace.
CREATE INDEX tags_tag_text_prefix_idx ON tags USING spgist (tag_text);
CREATE INDEX tags_subtag_text_prefix_idx ON tags USING spgist (subtag_text);
