CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS TRIGGER AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)',
                   'tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id);
    INSERT INTO tag_relationship_sets (name, scope, owner_domain_id)
    VALUES ('domain:' || NEW.tag_domain_id, 'local', NEW.tag_domain_id);
    RETURN NEW;
END;
$$ LANGUAGE plpgsql;
