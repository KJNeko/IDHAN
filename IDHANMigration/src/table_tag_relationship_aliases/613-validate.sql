CREATE TRIGGER validate_tag_relationships
    AFTER INSERT OR UPDATE OR DELETE
    ON tag_relationship_aliases
    FOR EACH STATEMENT
EXECUTE FUNCTION validate_tag_relationships();
