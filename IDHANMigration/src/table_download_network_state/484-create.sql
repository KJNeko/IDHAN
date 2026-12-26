CREATE TABLE download_network_state
(
    singleton BOOLEAN PRIMARY KEY CHECK (singleton),
    hosts     JSONB NOT NULL
);
