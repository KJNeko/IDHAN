CREATE OR REPLACE FUNCTION install_present_tag_triggers(relation REGCLASS) RETURNS VOID
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE OR REPLACE TRIGGER add_present_tag_mappings AFTER INSERT ON %s
                    REFERENCING NEW TABLE AS new_rows FOR EACH STATEMENT
                    EXECUTE FUNCTION add_present_tag_mappings()', relation);
    EXECUTE format('CREATE OR REPLACE TRIGGER add_moved_tags AFTER UPDATE ON %s
                    REFERENCING NEW TABLE AS new_rows FOR EACH STATEMENT
                    EXECUTE FUNCTION add_present_tag_mappings()', relation);
END;
$$;
