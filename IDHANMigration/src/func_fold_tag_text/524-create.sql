-- Case folding can produce decomposed sequences, so the result is normalized again.
CREATE OR REPLACE FUNCTION fold_tag_text(input TEXT) RETURNS TEXT
    LANGUAGE sql
    IMMUTABLE
    STRICT
    PARALLEL SAFE
AS
$$
SELECT NORMALIZE(CASEFOLD(NORMALIZE(input, NFC) COLLATE pg_unicode_fast), NFC);
$$;
