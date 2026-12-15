-- The owner foreign key requires the domain to exist before the set is inserted.
DROP TRIGGER trg_create_tag_domain_partitions ON tag_domains;
CREATE TRIGGER trg_create_tag_domain_partitions
    AFTER INSERT
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION createtagdomainpartitions();
