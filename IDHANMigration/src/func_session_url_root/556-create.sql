CREATE FUNCTION session_url_root() RETURNS trigger
    LANGUAGE plpgsql
    SET search_path FROM CURRENT
AS
$$
DECLARE
    expected_root INTEGER;
BEGIN
    -- Moving an existing item would invalidate the entire subtree. Retries keep their ancestry.
    IF TG_OP = 'UPDATE' THEN
        IF (NEW.session_url_id, NEW.session_id, NEW.parent_id, NEW.root_id) IS DISTINCT FROM (OLD.session_url_id, OLD.session_id, OLD.parent_id, OLD.root_id) THEN
            RAISE EXCEPTION 'Cannot change ancestry of session work %', OLD.session_url_id
                USING ERRCODE = '23514';
        END IF;
        RETURN NEW;
    END IF;

    IF NEW.parent_id IS NULL THEN
        expected_root := NEW.session_url_id;
    ELSE
        SELECT root_id
        INTO expected_root
        FROM session_urls_status
        WHERE session_url_id = NEW.parent_id
          AND session_id = NEW.session_id
            FOR KEY SHARE;

        IF NOT FOUND THEN
            RAISE EXCEPTION 'Parent % does not exist in session %', NEW.parent_id, NEW.session_id
                USING ERRCODE = '23503';
        END IF;
    END IF;

    IF NEW.root_id IS NOT NULL AND NEW.root_id <> expected_root THEN
        RAISE EXCEPTION 'Expected root % for session work %, got %', expected_root, NEW.session_url_id, NEW.root_id
            USING ERRCODE = '23514';
    END IF;
    NEW.root_id := expected_root;
    RETURN NEW;
END;
$$;
