CREATE TABLE recommended_subscription_records (
    recommendation_id integer NOT NULL,
    record_id integer NOT NULL
);

CREATE TABLE recommended_subscriptions (
    recommendation_id integer NOT NULL,
    generator text NOT NULL,
    origin text NOT NULL,
    parameters jsonb NOT NULL,
    label text,
    disabled boolean DEFAULT false NOT NULL
);

CREATE SEQUENCE recommended_subscriptions_recommendation_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE recommended_subscriptions_recommendation_id_seq OWNED BY recommended_subscriptions.recommendation_id;

CREATE TABLE subscription_groups (
    subscription_group_id integer NOT NULL,
    name text NOT NULL,
    generator text NOT NULL,
    interval_seconds bigint DEFAULT 2592000 NOT NULL,
    enabled boolean DEFAULT true NOT NULL,
    origin text DEFAULT ''::text NOT NULL,
    max_running integer DEFAULT 2 NOT NULL,
    idle_seconds bigint DEFAULT 0 NOT NULL,
    last_run_finished_at timestamp without time zone,
    target_files_per_check integer DEFAULT 3 NOT NULL,
    death_post_count integer DEFAULT 1 NOT NULL,
    death_period_seconds bigint DEFAULT 15552000 NOT NULL,
    min_interval_seconds bigint DEFAULT 3600 NOT NULL,
    max_interval_seconds bigint DEFAULT 604800 NOT NULL,
    CONSTRAINT subscription_groups_death_period_seconds_check CHECK (((death_period_seconds >= 86400) AND (death_period_seconds <= 315360000))),
    CONSTRAINT subscription_groups_death_post_count_check CHECK ((death_post_count >= 0)),
    CONSTRAINT subscription_groups_idle_seconds_check CHECK (((idle_seconds >= 0) AND (idle_seconds <= 31536000))),
    CONSTRAINT subscription_groups_interval_bounds_check CHECK ((min_interval_seconds <= max_interval_seconds)),
    CONSTRAINT subscription_groups_interval_seconds_check CHECK (((interval_seconds >= 60) AND (interval_seconds <= 31536000))),
    CONSTRAINT subscription_groups_max_interval_seconds_check CHECK (((max_interval_seconds >= 60) AND (max_interval_seconds <= 31536000))),
    CONSTRAINT subscription_groups_max_running_check CHECK (((max_running >= 1) AND (max_running <= 100))),
    CONSTRAINT subscription_groups_min_interval_seconds_check CHECK (((min_interval_seconds >= 60) AND (min_interval_seconds <= 31536000))),
    CONSTRAINT subscription_groups_name_check CHECK (((length(name) >= 1) AND (length(name) <= 200))),
    CONSTRAINT subscription_groups_target_files_per_check_check CHECK ((target_files_per_check > 0))
);

CREATE SEQUENCE subscription_groups_subscription_group_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE subscription_groups_subscription_group_id_seq OWNED BY subscription_groups.subscription_group_id;

CREATE TABLE subscription_values (
    subscription_id integer NOT NULL,
    key text NOT NULL,
    value jsonb NOT NULL,
    lifetime_seconds bigint,
    expires_at timestamp without time zone,
    CONSTRAINT subscription_values_check CHECK (((lifetime_seconds IS NULL) = (expires_at IS NULL))),
    CONSTRAINT subscription_values_lifetime_seconds_check CHECK ((lifetime_seconds >= 0))
);

CREATE TABLE subscriptions (
    subscription_id integer NOT NULL,
    "values" json NOT NULL,
    enabled boolean DEFAULT true NOT NULL,
    next_run_at timestamp with time zone DEFAULT now() NOT NULL,
    initial_sync_complete boolean DEFAULT false NOT NULL,
    last_finished_at timestamp with time zone,
    last_error text,
    latest_post_at timestamp without time zone,
    dead boolean DEFAULT false NOT NULL,
    subscription_group_id integer NOT NULL,
    session_id integer,
    run_requested boolean DEFAULT false NOT NULL,
    force_sync_requested boolean DEFAULT false NOT NULL,
    seconds_per_post double precision,
    last_successful_run_started_at timestamp with time zone,
    last_imported_count bigint,
    rate_post_count bigint,
    rate_window_seconds bigint
);

CREATE TABLE subscriptions_log (
    subscription_id integer,
    record_id integer
);

CREATE SEQUENCE subscriptions_subscription_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;

ALTER SEQUENCE subscriptions_subscription_id_seq OWNED BY subscriptions.subscription_id;

ALTER TABLE ONLY recommended_subscriptions ALTER COLUMN recommendation_id SET DEFAULT nextval('recommended_subscriptions_recommendation_id_seq'::regclass);

ALTER TABLE ONLY subscription_groups ALTER COLUMN subscription_group_id SET DEFAULT nextval('subscription_groups_subscription_group_id_seq'::regclass);

ALTER TABLE ONLY subscriptions ALTER COLUMN subscription_id SET DEFAULT nextval('subscriptions_subscription_id_seq'::regclass);

SELECT pg_catalog.setval('recommended_subscriptions_recommendation_id_seq', 1, false);

SELECT pg_catalog.setval('subscription_groups_subscription_group_id_seq', 1, false);

SELECT pg_catalog.setval('subscriptions_subscription_id_seq', 1, false);

ALTER TABLE ONLY recommended_subscription_records
    ADD CONSTRAINT recommended_subscription_records_pkey PRIMARY KEY (recommendation_id, record_id);

ALTER TABLE ONLY recommended_subscriptions
    ADD CONSTRAINT recommended_subscriptions_generator_origin_parameters_key UNIQUE (generator, origin, parameters);

ALTER TABLE ONLY recommended_subscriptions
    ADD CONSTRAINT recommended_subscriptions_pkey PRIMARY KEY (recommendation_id);

ALTER TABLE ONLY subscription_groups
    ADD CONSTRAINT subscription_groups_pkey PRIMARY KEY (subscription_group_id);

ALTER TABLE ONLY subscription_values
    ADD CONSTRAINT subscription_values_pkey PRIMARY KEY (subscription_id, key);

ALTER TABLE ONLY subscriptions
    ADD CONSTRAINT subscriptions_pkey PRIMARY KEY (subscription_id);

ALTER TABLE ONLY subscriptions
    ADD CONSTRAINT subscriptions_session_id_key UNIQUE (session_id);

CREATE INDEX subscriptions_due_idx ON subscriptions USING btree (next_run_at) WHERE enabled;

CREATE UNIQUE INDEX subscriptions_group_parameters_idx ON subscriptions USING btree (subscription_group_id, (("values")::jsonb));

CREATE INDEX subscriptions_log_lookup_idx ON subscriptions_log USING btree (subscription_id, record_id);

ALTER TABLE ONLY recommended_subscription_records
    ADD CONSTRAINT recommended_subscription_records_recommendation_id_fkey FOREIGN KEY (recommendation_id) REFERENCES recommended_subscriptions(recommendation_id) ON DELETE CASCADE;

ALTER TABLE ONLY recommended_subscription_records
    ADD CONSTRAINT recommended_subscription_records_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id) ON DELETE CASCADE;

ALTER TABLE ONLY subscription_values
    ADD CONSTRAINT subscription_values_subscription_id_fkey FOREIGN KEY (subscription_id) REFERENCES subscriptions(subscription_id) ON DELETE CASCADE;

ALTER TABLE ONLY subscriptions_log
    ADD CONSTRAINT subscriptions_log_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id) ON DELETE CASCADE;

ALTER TABLE ONLY subscriptions_log
    ADD CONSTRAINT subscriptions_log_subscription_id_fkey FOREIGN KEY (subscription_id) REFERENCES subscriptions(subscription_id) ON DELETE CASCADE;

ALTER TABLE ONLY subscriptions
    ADD CONSTRAINT subscriptions_session_id_fkey FOREIGN KEY (session_id) REFERENCES download_sessions(session_id) ON DELETE SET NULL;

ALTER TABLE ONLY subscriptions
    ADD CONSTRAINT subscriptions_subscription_group_id_fkey FOREIGN KEY (subscription_group_id) REFERENCES subscription_groups(subscription_group_id) ON DELETE CASCADE;

SET LOCAL check_function_bodies = DEFAULT;
