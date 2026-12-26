CREATE TYPE session_url_status AS ENUM (
    'pending',
    'active',
    'canceled',
    'failed_error',
    'completed',
    'skipped'
);

CREATE FUNCTION session_url_root() RETURNS trigger
    LANGUAGE plpgsql
    SET search_path TO 'idhan', 'public'
    AS $$ DECLARE expected_root INTEGER; BEGIN IF TG_OP = 'UPDATE' THEN IF (NEW.session_url_id, NEW.session_id, NEW.parent_id, NEW.root_id) IS DISTINCT FROM (OLD.session_url_id, OLD.session_id, OLD.parent_id, OLD.root_id) THEN RAISE EXCEPTION 'Cannot change ancestry of session work %', OLD.session_url_id USING ERRCODE = '23514'; END IF; RETURN NEW; END IF; IF NEW.parent_id IS NULL THEN expected_root := NEW.session_url_id; ELSE SELECT root_id INTO expected_root FROM session_urls_status WHERE session_url_id = NEW.parent_id AND session_id = NEW.session_id FOR KEY SHARE; IF NOT FOUND THEN RAISE EXCEPTION 'Parent % does not exist in session %', NEW.parent_id, NEW.session_id USING ERRCODE = '23503'; END IF; END IF; IF NEW.root_id IS NOT NULL AND NEW.root_id <> expected_root THEN RAISE EXCEPTION 'Expected root % for session work %, got %', expected_root, NEW.session_url_id, NEW.root_id USING ERRCODE = '23514'; END IF; NEW.root_id := expected_root; RETURN NEW; END; $$;

CREATE TABLE bandwidth_hosts (
    host_id integer NOT NULL,
    host text NOT NULL
);

CREATE SEQUENCE bandwidth_hosts_host_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE bandwidth_hosts_host_id_seq OWNED BY bandwidth_hosts.host_id;

CREATE TABLE bandwidth_logs (
    "timestamp" bigint NOT NULL,
    bytes_received bigint NOT NULL,
    host_id integer NOT NULL,
    CONSTRAINT bandwidth_logs_bytes_received_check CHECK ((bytes_received >= 0))
);

CREATE TABLE download_sessions (
    session_id integer NOT NULL,
    name text NOT NULL,
    subscription boolean DEFAULT false NOT NULL
);

CREATE SEQUENCE download_sessions_session_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE download_sessions_session_id_seq OWNED BY download_sessions.session_id;

CREATE TABLE downloader_cookies (
    name text NOT NULL,
    domain text NOT NULL,
    path text NOT NULL,
    value text NOT NULL,
    secure boolean DEFAULT false NOT NULL,
    host_only boolean DEFAULT false NOT NULL,
    expires timestamp with time zone NOT NULL
);

CREATE TABLE downloader_learned_hosts (
    parser_id text NOT NULL,
    origin text NOT NULL,
    url_class_id text NOT NULL
);

CREATE TABLE downloader_rate_limits (
    paused_until timestamp with time zone NOT NULL,
    hostname text NOT NULL
);

CREATE TABLE downloader_secrets (
    hostname text NOT NULL,
    secrets jsonb NOT NULL,
    CONSTRAINT downloader_secrets_secrets_check CHECK ((jsonb_typeof(secrets) = 'object'::text))
);

CREATE TABLE downloader_user_agents (
    hostname text NOT NULL,
    user_agent text NOT NULL,
    CONSTRAINT downloader_user_agents_user_agent_check CHECK ((user_agent <> ''::text))
);

CREATE TABLE session_generator_invocation (
    session_url_id integer NOT NULL,
    payload jsonb NOT NULL
);

CREATE TABLE session_url_import (
    session_url_id integer NOT NULL,
    payload jsonb NOT NULL
);

CREATE TABLE session_url_records (
    session_url_id integer NOT NULL,
    record_id integer NOT NULL,
    imported_time timestamp without time zone,
    existing boolean
);

CREATE TABLE session_urls_status (
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    finished_at timestamp with time zone,
    session_id integer NOT NULL,
    session_url_id integer NOT NULL,
    parent_id integer,
    status session_url_status DEFAULT 'pending'::session_url_status NOT NULL,
    url text,
    tags jsonb,
    error_message text,
    url_id integer,
    root_id integer NOT NULL,
    CONSTRAINT session_urls_status_root_check CHECK (((parent_id IS NULL) = (root_id = session_url_id))),
    CONSTRAINT session_urls_status_url_id_check CHECK (((url_id IS NULL) OR (url IS NOT NULL)))
);

CREATE SEQUENCE session_urls_status_session_url_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE session_urls_status_session_url_id_seq OWNED BY session_urls_status.session_url_id;

ALTER TABLE ONLY bandwidth_hosts ALTER COLUMN host_id SET DEFAULT nextval('bandwidth_hosts_host_id_seq'::regclass);

ALTER TABLE ONLY download_sessions ALTER COLUMN session_id SET DEFAULT nextval('download_sessions_session_id_seq'::regclass);

ALTER TABLE ONLY session_urls_status ALTER COLUMN session_url_id SET DEFAULT nextval('session_urls_status_session_url_id_seq'::regclass);

SELECT pg_catalog.setval('bandwidth_hosts_host_id_seq', 1, false);

SELECT pg_catalog.setval('download_sessions_session_id_seq', 1, false);

SELECT pg_catalog.setval('session_urls_status_session_url_id_seq', 1, false);

ALTER TABLE ONLY bandwidth_hosts
    ADD CONSTRAINT bandwidth_hosts_host_key UNIQUE (host);

ALTER TABLE ONLY bandwidth_hosts
    ADD CONSTRAINT bandwidth_hosts_pkey PRIMARY KEY (host_id);

ALTER TABLE ONLY bandwidth_logs
    ADD CONSTRAINT bandwidth_logs_pkey PRIMARY KEY (host_id, "timestamp");

ALTER TABLE ONLY download_sessions
    ADD CONSTRAINT download_sessions_pkey PRIMARY KEY (session_id);

ALTER TABLE ONLY downloader_cookies
    ADD CONSTRAINT downloader_cookies_pkey PRIMARY KEY (name, domain, path);

ALTER TABLE ONLY downloader_learned_hosts
    ADD CONSTRAINT downloader_learned_hosts_pkey PRIMARY KEY (origin, url_class_id, parser_id);

ALTER TABLE ONLY downloader_rate_limits
    ADD CONSTRAINT downloader_rate_limits_pkey PRIMARY KEY (hostname);

ALTER TABLE ONLY downloader_secrets
    ADD CONSTRAINT downloader_secrets_pkey PRIMARY KEY (hostname);

ALTER TABLE ONLY downloader_user_agents
    ADD CONSTRAINT downloader_user_agents_pkey PRIMARY KEY (hostname);

ALTER TABLE ONLY session_generator_invocation
    ADD CONSTRAINT session_generator_invocation_pkey PRIMARY KEY (session_url_id);

ALTER TABLE ONLY session_url_import
    ADD CONSTRAINT session_url_import_pkey PRIMARY KEY (session_url_id);

ALTER TABLE ONLY session_url_records
    ADD CONSTRAINT session_url_records_pkey PRIMARY KEY (session_url_id, record_id);

ALTER TABLE ONLY session_urls_status
    ADD CONSTRAINT session_urls_status_pkey PRIMARY KEY (session_url_id);

CREATE INDEX bandwidth_logs_timestamp_host_id_idx ON bandwidth_logs USING btree ("timestamp", host_id);

CREATE UNIQUE INDEX download_sessions_name_lower_idx ON download_sessions USING btree (lower(name));

CREATE INDEX downloader_cookies_expires_idx ON downloader_cookies USING btree (expires);

CREATE INDEX session_urls_status_followed_url_idx ON session_urls_status USING btree (parent_id, md5(url)) WHERE ((parent_id IS NOT NULL) AND (url IS NOT NULL));

CREATE INDEX session_urls_status_parent_idx ON session_urls_status USING btree (parent_id) WHERE (parent_id IS NOT NULL);

CREATE INDEX session_urls_status_root_id_idx ON session_urls_status USING btree (root_id, session_url_id);

CREATE INDEX session_urls_status_root_idx ON session_urls_status USING btree (session_id, session_url_id) WHERE (parent_id IS NULL);

CREATE INDEX session_urls_status_seen_url_idx ON session_urls_status USING btree (session_id, md5(url)) WHERE (url IS NOT NULL);

CREATE INDEX session_urls_status_session_idx ON session_urls_status USING btree (session_id);

CREATE INDEX session_urls_status_url_identity_idx ON session_urls_status USING btree (url_id, session_id) WHERE (url_id IS NOT NULL);

CREATE TRIGGER trg_session_url_root BEFORE INSERT OR UPDATE OF session_url_id, session_id, parent_id, root_id ON session_urls_status FOR EACH ROW EXECUTE FUNCTION session_url_root();

ALTER TABLE ONLY bandwidth_logs
    ADD CONSTRAINT bandwidth_logs_host_id_fkey FOREIGN KEY (host_id) REFERENCES bandwidth_hosts(host_id);

ALTER TABLE ONLY session_generator_invocation
    ADD CONSTRAINT session_generator_invocation_session_url_id_fkey FOREIGN KEY (session_url_id) REFERENCES session_urls_status(session_url_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_url_import
    ADD CONSTRAINT session_url_import_session_url_id_fkey FOREIGN KEY (session_url_id) REFERENCES session_urls_status(session_url_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_url_records
    ADD CONSTRAINT session_url_records_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_url_records
    ADD CONSTRAINT session_url_records_session_url_id_fkey FOREIGN KEY (session_url_id) REFERENCES session_urls_status(session_url_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_urls_status
    ADD CONSTRAINT session_urls_status_parent_id_fkey FOREIGN KEY (parent_id) REFERENCES session_urls_status(session_url_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_urls_status
    ADD CONSTRAINT session_urls_status_session_id_fkey FOREIGN KEY (session_id) REFERENCES download_sessions(session_id) ON DELETE CASCADE;

ALTER TABLE ONLY session_urls_status
    ADD CONSTRAINT session_urls_status_url_id_fkey FOREIGN KEY (url_id) REFERENCES urls(url_id) ON DELETE SET NULL;
