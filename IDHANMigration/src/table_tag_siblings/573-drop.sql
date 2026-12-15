DO
$$
    BEGIN
        IF (SELECT COUNT(*) FROM tag_siblings) <> (SELECT COUNT(*) FROM tag_relationship_siblings) THEN
            RAISE EXCEPTION 'Incomplete migration of tag_siblings';
        END IF;
    END;
$$;
DROP TABLE tag_siblings;
