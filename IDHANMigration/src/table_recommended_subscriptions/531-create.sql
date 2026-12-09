CREATE TABLE recommended_subscriptions
(
    recommendation_id SERIAL PRIMARY KEY,
    generator         TEXT    NOT NULL,
    origin            TEXT    NOT NULL,
    parameters        JSONB   NOT NULL,
    label             TEXT,
    disabled          BOOLEAN NOT NULL DEFAULT false,
    UNIQUE (generator, origin, parameters)
);
