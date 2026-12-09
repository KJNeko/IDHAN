CREATE OR REPLACE FUNCTION casefold_namespace()
    RETURNS TRIGGER
AS
$$
BEGIN
    new.namespace_text = fold_tag_text(new.namespace_text);
    RETURN new;
END;
$$ LANGUAGE plpgsql;

CREATE OR REPLACE TRIGGER tag_namespaces_before_insert
    BEFORE INSERT OR UPDATE OF namespace_text
    ON tag_namespaces
    FOR EACH ROW
EXECUTE FUNCTION casefold_namespace();
