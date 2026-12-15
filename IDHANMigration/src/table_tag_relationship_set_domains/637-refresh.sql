DROP TRIGGER validate_tag_relationships ON tag_relationship_set_domains;

CREATE TRIGGER refresh_relationships_insert
    AFTER INSERT
    ON tag_relationship_set_domains
    REFERENCING NEW TABLE AS new_rows
    FOR EACH STATEMENT
EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');

CREATE TRIGGER refresh_relationships_update
    AFTER UPDATE
    ON tag_relationship_set_domains
    REFERENCING OLD TABLE AS old_rows NEW TABLE AS new_rows
    FOR EACH STATEMENT
EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');

CREATE TRIGGER refresh_relationships_delete
    AFTER DELETE
    ON tag_relationship_set_domains
    REFERENCING OLD TABLE AS old_rows
    FOR EACH STATEMENT
EXECUTE FUNCTION validate_tag_relationships('tag_domain_id');
