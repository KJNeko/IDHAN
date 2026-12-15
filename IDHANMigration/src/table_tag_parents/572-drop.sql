DO
$$
    BEGIN
        IF (SELECT COUNT(*) FROM tag_parents) <> (SELECT COUNT(*) FROM tag_relationship_parents) THEN
            RAISE EXCEPTION 'Incomplete migration of tag_parents';
        END IF;
    END;
$$;
DROP TABLE tag_parents;
