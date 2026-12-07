CREATE OR REPLACE FUNCTION casefold_subtag()
    RETURNS TRIGGER
AS
$$
BEGIN
    new.subtag_text = fold_tag_text(new.subtag_text);
    RETURN new;
END;
$$ LANGUAGE plpgsql;

CREATE OR REPLACE TRIGGER tag_subtags_before_insert
    BEFORE INSERT OR UPDATE OF subtag_text
    ON tags
    FOR EACH ROW
EXECUTE FUNCTION casefold_subtag();
