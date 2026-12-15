DO
$$
    BEGIN
        IF (SELECT COUNT(*) FROM tag_aliases) <> (SELECT COUNT(*) FROM tag_relationship_aliases) THEN
            RAISE EXCEPTION 'Incomplete migration of tag_aliases';
        END IF;
    END;
$$;
DROP TABLE tag_aliases;
