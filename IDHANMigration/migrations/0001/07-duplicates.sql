CREATE FUNCTION discard_ruled_distance() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN DELETE FROM hamming_distance hamming USING duplicate_group_members(new.lesser_record_id) AS left_member(record_id), duplicate_group_members(new.greater_record_id) AS right_member(record_id) WHERE hamming.left_id = LEAST(left_member.record_id, right_member.record_id) AND hamming.right_id = GREATEST(left_member.record_id, right_member.record_id); RETURN NULL; END; $$;

CREATE FUNCTION duplicate_group_members(king integer) RETURNS SETOF integer
    LANGUAGE sql STABLE
    AS $$ SELECT record_id FROM duplicate_members WHERE king_id = king UNION ALL SELECT king WHERE NOT EXISTS (SELECT 1 FROM duplicate_members WHERE record_id = king); $$;

CREATE FUNCTION duplicate_king(record integer) RETURNS integer
    LANGUAGE sql STABLE
    AS $$ SELECT COALESCE((SELECT king_id FROM duplicate_members WHERE record_id = record), record); $$;

CREATE FUNCTION insert_duplicate_pair(worse_ids integer[], better_ids integer[]) RETURNS void
    LANGUAGE plpgsql
    AS $$ DECLARE pair_index INTEGER; BEGIN IF worse_ids IS NULL OR better_ids IS NULL OR cardinality(worse_ids) <> cardinality(better_ids) OR array_position(worse_ids, NULL) IS NOT NULL OR array_position(better_ids, NULL) IS NOT NULL THEN RAISE EXCEPTION 'Duplicate pair arrays must have the same length and contain no nulls'; END IF; FOR pair_index IN 1..cardinality(worse_ids) LOOP PERFORM insert_duplicate_pair(worse_ids[pair_index], better_ids[pair_index]); END LOOP; END; $$;

CREATE FUNCTION insert_duplicate_pair(worse integer, better integer) RETURNS void
    LANGUAGE plpgsql
    AS $$ DECLARE worse_root INTEGER; better_root INTEGER; new_root INTEGER; moved_ids INTEGER[]; affected_ids INTEGER[]; BEGIN PERFORM pg_advisory_xact_lock(16609, 1); IF worse = better THEN RETURN; END IF; worse_root := duplicate_king(worse); better_root := duplicate_king(better); new_root := better_root; IF worse_root = better_root THEN IF worse <> worse_root THEN RETURN; END IF; new_root := better; END IF; INSERT INTO duplicate_members (record_id, king_id) VALUES (new_root, new_root) ON CONFLICT (record_id) DO NOTHING; IF worse = worse_root THEN WITH moved AS ( UPDATE duplicate_members SET king_id = new_root WHERE king_id = worse_root RETURNING record_id) SELECT array_agg(record_id) INTO moved_ids FROM moved; INSERT INTO duplicate_members (record_id, king_id) VALUES (worse, new_root) ON CONFLICT (record_id) DO NOTHING; moved_ids := COALESCE(moved_ids, ARRAY [worse]); INSERT INTO alternative_records (lesser_record_id, greater_record_id) SELECT LEAST(new_root, other_id), GREATEST(new_root, other_id) FROM (SELECT CASE WHEN lesser_record_id = worse_root THEN greater_record_id ELSE lesser_record_id END AS other_id FROM alternative_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root) rulings WHERE other_id <> new_root ON CONFLICT DO NOTHING; DELETE FROM alternative_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root; INSERT INTO unrelated_records (lesser_record_id, greater_record_id) SELECT LEAST(new_root, other_id), GREATEST(new_root, other_id) FROM (SELECT CASE WHEN lesser_record_id = worse_root THEN greater_record_id ELSE lesser_record_id END AS other_id FROM unrelated_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root) rulings WHERE other_id <> new_root ON CONFLICT DO NOTHING; DELETE FROM unrelated_records WHERE lesser_record_id = worse_root OR greater_record_id = worse_root; ELSE SELECT array_agg(record_id) INTO affected_ids FROM (SELECT duplicate_group_members(worse_root) AS record_id UNION SELECT duplicate_group_members(better_root)) members; UPDATE duplicate_members SET king_id = new_root WHERE record_id = worse; moved_ids := ARRAY [worse]; END IF; DELETE FROM hamming_distance WHERE (left_id = ANY (moved_ids) OR right_id = ANY (moved_ids)) AND pair_is_ruled(left_id, right_id); IF affected_ids IS NOT NULL THEN INSERT INTO hamming_distance_queue (record_id) SELECT unnest(affected_ids) ON CONFLICT (record_id) DO NOTHING; END IF; END; $$;

CREATE FUNCTION lock_relationship_changes() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN PERFORM pg_advisory_xact_lock(16609, 1); RETURN NULL; END; $$;

CREATE FUNCTION normalize_ruled_pair() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ DECLARE lesser_king INTEGER := duplicate_king(new.lesser_record_id); greater_king INTEGER := duplicate_king(new.greater_record_id); BEGIN IF lesser_king = greater_king THEN RETURN NULL; END IF; new.lesser_record_id := LEAST(lesser_king, greater_king); new.greater_record_id := GREATEST(lesser_king, greater_king); RETURN new; END; $$;

CREATE FUNCTION pair_is_ruled(record_a integer, record_b integer) RETURNS boolean
    LANGUAGE sql STABLE
    AS $$ WITH roots AS MATERIALIZED (SELECT duplicate_king(record_a) AS a, duplicate_king(record_b) AS b) SELECT roots.a = roots.b OR EXISTS (SELECT 1 FROM alternative_records alternative WHERE alternative.lesser_record_id = LEAST(roots.a, roots.b) AND alternative.greater_record_id = GREATEST(roots.a, roots.b)) OR EXISTS (SELECT 1 FROM unrelated_records unrelated WHERE unrelated.lesser_record_id = LEAST(roots.a, roots.b) AND unrelated.greater_record_id = GREATEST(roots.a, roots.b)) FROM roots; $$;

CREATE FUNCTION queue_hamming_distance() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN INSERT INTO hamming_distance_queue (record_id) VALUES (new.record_id) ON CONFLICT (record_id) DO NOTHING; RETURN new; END; $$;

CREATE FUNCTION remove_duplicate_pair(record_a integer, record_b integer) RETURNS boolean
    LANGUAGE plpgsql
    AS $$ DECLARE affected_ids INTEGER[]; removed INTEGER; BEGIN PERFORM pg_advisory_xact_lock(16609, 1); SELECT record_id INTO removed FROM duplicate_members WHERE record_id <> king_id AND ((record_id = record_a AND king_id = record_b) OR (record_id = record_b AND king_id = record_a)); IF removed IS NULL THEN RETURN FALSE; END IF; SELECT array_agg(record_id) INTO affected_ids FROM duplicate_group_members(duplicate_king(removed)) AS member(record_id); UPDATE duplicate_members SET king_id = removed WHERE record_id = removed; INSERT INTO hamming_distance_queue (record_id) SELECT unnest(affected_ids) ON CONFLICT (record_id) DO NOTHING; RETURN TRUE; END; $$;

CREATE FUNCTION requeue_ruled_distance() RETURNS trigger
    LANGUAGE plpgsql
    AS $$ BEGIN IF pair_is_ruled(old.lesser_record_id, old.greater_record_id) THEN RETURN NULL; END IF; INSERT INTO hamming_distance_queue (record_id) SELECT duplicate_group_members(duplicate_king(old.lesser_record_id)) UNION SELECT duplicate_group_members(duplicate_king(old.greater_record_id)) ON CONFLICT (record_id) DO NOTHING; RETURN NULL; END; $$;

CREATE TABLE alternative_records (
    lesser_record_id integer NOT NULL,
    greater_record_id integer NOT NULL,
    CONSTRAINT alternative_records_check CHECK ((lesser_record_id < greater_record_id))
);

CREATE TABLE duplicate_members (
    record_id integer NOT NULL,
    king_id integer NOT NULL
);

CREATE TABLE hamming_distance (
    left_id integer NOT NULL,
    right_id integer NOT NULL,
    distance smallint,
    CONSTRAINT hamming_distance_check CHECK ((left_id < right_id)),
    CONSTRAINT hamming_distance_distance_check CHECK ((distance <= 8))
);

CREATE TABLE hamming_distance_queue (
    record_id integer NOT NULL
);

CREATE TABLE unrelated_records (
    lesser_record_id integer NOT NULL,
    greater_record_id integer NOT NULL,
    CONSTRAINT unrelated_records_check CHECK ((lesser_record_id < greater_record_id))
);

ALTER TABLE ONLY alternative_records
    ADD CONSTRAINT alternative_records_pkey PRIMARY KEY (lesser_record_id, greater_record_id);

ALTER TABLE ONLY duplicate_members
    ADD CONSTRAINT duplicate_members_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY hamming_distance
    ADD CONSTRAINT hamming_distance_pkey PRIMARY KEY (left_id, right_id);

ALTER TABLE ONLY hamming_distance_queue
    ADD CONSTRAINT hamming_distance_queue_pkey PRIMARY KEY (record_id);

ALTER TABLE ONLY unrelated_records
    ADD CONSTRAINT unrelated_records_pkey PRIMARY KEY (lesser_record_id, greater_record_id);

CREATE INDEX alternative_records_greater_record_id_idx ON alternative_records USING btree (greater_record_id);

CREATE INDEX duplicate_members_king_id_idx ON duplicate_members USING btree (king_id);

CREATE INDEX hamming_distance_distance_idx ON hamming_distance USING btree (distance);

CREATE INDEX hamming_distance_right_id_idx ON hamming_distance USING btree (right_id);

CREATE INDEX unrelated_records_greater_record_id_idx ON unrelated_records USING btree (greater_record_id);

CREATE TRIGGER trg_discard_alternative_distance AFTER INSERT ON alternative_records FOR EACH ROW EXECUTE FUNCTION discard_ruled_distance();

CREATE TRIGGER trg_discard_unrelated_distance AFTER INSERT ON unrelated_records FOR EACH ROW EXECUTE FUNCTION discard_ruled_distance();

CREATE TRIGGER trg_lock_alternative_changes BEFORE INSERT OR DELETE OR UPDATE ON alternative_records FOR EACH STATEMENT EXECUTE FUNCTION lock_relationship_changes();

CREATE TRIGGER trg_lock_unrelated_changes BEFORE INSERT OR DELETE OR UPDATE ON unrelated_records FOR EACH STATEMENT EXECUTE FUNCTION lock_relationship_changes();

CREATE TRIGGER trg_normalize_alternative_pair BEFORE INSERT ON alternative_records FOR EACH ROW EXECUTE FUNCTION normalize_ruled_pair();

CREATE TRIGGER trg_normalize_unrelated_pair BEFORE INSERT ON unrelated_records FOR EACH ROW EXECUTE FUNCTION normalize_ruled_pair();

CREATE TRIGGER trg_queue_hamming_distance_insert AFTER INSERT ON image_metadata FOR EACH ROW WHEN ((new.phash IS NOT NULL)) EXECUTE FUNCTION queue_hamming_distance();

CREATE TRIGGER trg_queue_hamming_distance_update AFTER UPDATE OF phash ON image_metadata FOR EACH ROW WHEN ((old.phash IS DISTINCT FROM new.phash)) EXECUTE FUNCTION queue_hamming_distance();

CREATE TRIGGER trg_requeue_alternative_distance AFTER DELETE ON alternative_records FOR EACH ROW EXECUTE FUNCTION requeue_ruled_distance();

CREATE TRIGGER trg_requeue_unrelated_distance AFTER DELETE ON unrelated_records FOR EACH ROW EXECUTE FUNCTION requeue_ruled_distance();

ALTER TABLE ONLY alternative_records
    ADD CONSTRAINT alternative_records_greater_record_id_fkey FOREIGN KEY (greater_record_id) REFERENCES records(record_id);

ALTER TABLE ONLY alternative_records
    ADD CONSTRAINT alternative_records_lesser_record_id_fkey FOREIGN KEY (lesser_record_id) REFERENCES records(record_id);

ALTER TABLE ONLY duplicate_members
    ADD CONSTRAINT duplicate_members_king_id_fkey FOREIGN KEY (king_id) REFERENCES records(record_id);

ALTER TABLE ONLY duplicate_members
    ADD CONSTRAINT duplicate_members_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id) ON DELETE CASCADE;

ALTER TABLE ONLY hamming_distance
    ADD CONSTRAINT hamming_distance_left_id_fkey FOREIGN KEY (left_id) REFERENCES records(record_id);

ALTER TABLE ONLY hamming_distance_queue
    ADD CONSTRAINT hamming_distance_queue_record_id_fkey FOREIGN KEY (record_id) REFERENCES records(record_id);

ALTER TABLE ONLY hamming_distance
    ADD CONSTRAINT hamming_distance_right_id_fkey FOREIGN KEY (right_id) REFERENCES records(record_id);

ALTER TABLE ONLY unrelated_records
    ADD CONSTRAINT unrelated_records_greater_record_id_fkey FOREIGN KEY (greater_record_id) REFERENCES records(record_id);

ALTER TABLE ONLY unrelated_records
    ADD CONSTRAINT unrelated_records_lesser_record_id_fkey FOREIGN KEY (lesser_record_id) REFERENCES records(record_id);
