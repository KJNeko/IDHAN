-- A private set lives and dies with its domain. Shared sets require explicit subscriptions.
CREATE TABLE tag_relationship_sets
(
    relationship_set_id INTEGER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name                TEXT NOT NULL UNIQUE,
    scope               TEXT NOT NULL CHECK (scope IN ('local', 'shared')),
    owner_domain_id     SMALLINT UNIQUE REFERENCES tag_domains ON DELETE CASCADE,
    CHECK ((scope = 'local') = (owner_domain_id IS NOT NULL)),
    UNIQUE (relationship_set_id, scope)
);

INSERT INTO tag_relationship_sets (name, scope, owner_domain_id)
SELECT 'domain:' || tag_domain_id, 'local', tag_domain_id
FROM tag_domains;
