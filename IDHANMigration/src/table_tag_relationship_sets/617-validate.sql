CREATE TRIGGER validate_tag_relationships
    AFTER INSERT OR UPDATE OR DELETE
    ON tag_relationship_sets
    FOR EACH STATEMENT
EXECUTE FUNCTION validate_tag_relationships();

-- Validate the imported graph before committing the cutover. A zero-row
-- update invokes the statement trigger without modifying any source rows.
UPDATE tag_relationship_sets
SET name = name
WHERE FALSE;
