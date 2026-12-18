CREATE TABLE auth_keys (
    key_id integer NOT NULL,
    key_hash bytea NOT NULL,
    CONSTRAINT auth_keys_key_hash_check CHECK ((length(key_hash) = 32))
);

CREATE SEQUENCE auth_keys_key_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE auth_keys_key_id_seq OWNED BY auth_keys.key_id;

ALTER TABLE ONLY auth_keys ALTER COLUMN key_id SET DEFAULT nextval('auth_keys_key_id_seq'::regclass);

SELECT pg_catalog.setval('auth_keys_key_id_seq', 1, false);

ALTER TABLE ONLY auth_keys
    ADD CONSTRAINT auth_keys_key_hash_key UNIQUE (key_hash);

ALTER TABLE ONLY auth_keys
    ADD CONSTRAINT auth_keys_pkey PRIMARY KEY (key_id);
