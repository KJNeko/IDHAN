"""Generate a rolled-back psql test comparing incremental results to a Python evaluator."""

from random import Random
from string import ascii_lowercase

from test_tags_relationships import resolve


def generate(seed, steps):
    rng = Random(seed)
    print(r"""
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path=idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts=on;
DO $$
DECLARE
    d smallint;
    s integer;
    t integer;
    r integer;
    tags_here integer[];
BEGIN
    INSERT INTO tag_domains(domain_name) VALUES(gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
    INSERT INTO tag_relationship_sets(name) VALUES(gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
    INSERT INTO tag_relationship_sets(name) VALUES(gen_random_uuid()::text) RETURNING relationship_set_id INTO t;
    INSERT INTO records(sha256) VALUES(sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
    INSERT INTO file_info(record_id,size,extension) VALUES(r,100,'jpg');
    SELECT array_agg(tag_id ORDER BY subtag_text) INTO tags_here
    FROM createbatchtags(array_fill('history'::text,ARRAY[12]),string_to_array('abcdefghijkl',NULL));
""")
    stored = set()
    applied = set()
    rules = {owner: {kind: set() for kind in ("aliases", "parents", "siblings")} for owner in "dst"}

    def tag(letter):
        return f"tags_here[{ascii_lowercase.index(letter) + 1}]"

    def evaluate(inputs, owners):
        def edges(kind):
            return set().union(*(rules[owner][kind] for owner in owners))

        return resolve(inputs, edges("parents"), dict(edges("aliases")), edges("siblings"))

    def check(expected, relation, step):
        tags = ",".join(map(tag, sorted(expected)))
        print(f"""    ASSERT ARRAY(SELECT tag_id FROM {relation} WHERE tag_domain_id=d AND record_id=r ORDER BY 1)
        =ARRAY(SELECT unnest(ARRAY[{tags}]::integer[]) ORDER BY 1), 'seed {seed}, edit {step}, {relation}';""")

    def toggle(table, fields, values, collection, item):
        if item in collection:
            print(f"    DELETE FROM {table} WHERE ({fields})=({values});")
            collection.remove(item)
        else:
            print(f"    INSERT INTO {table} VALUES({values});")
            collection.add(item)

    for i in range(steps):
        # Alias pairs stay within groups. All other dependencies point to
        # later groups, so every intermediate configuration is acyclic.
        owner = rng.choice("dst")
        kind = rng.choice(["mapping", "mapping", "selection", "parents", "siblings", "aliases"])
        if kind == "mapping":
            letter = rng.choice("abcdefghijkl")
            toggle("tag_mappings", "record_id,tag_id,tag_domain_id", f"r,{tag(letter)},d", stored, letter)
        elif kind == "selection":
            selected = rng.choice("st")
            toggle("tag_relationship_set_domains", "relationship_set_id,tag_domain_id",
                   f"{selected},d", applied, selected)
        else:
            if kind == "aliases":
                x, y = rng.choice(["ab", "bc", "de", "ef", "gh", "hi"])
            else:
                x, y = rng.choice(["ad", "be", "bf", "ag", "eg", "fh", "gj", "hk", "jl", "kl"])
            prefix, column = ("tag_domain_", "tag_domain_id") if owner == "d" else ("tag_relationship_",
                                                                                    "relationship_set_id")
            fields = {"aliases": "source_tag_id,target_tag_id", "parents": "child_tag_id,parent_tag_id",
                      "siblings": "older_id,younger_id"}[kind]
            toggle(prefix + kind, f"{column},{fields}", f"{owner},{tag(x)},{tag(y)}", rules[owner][kind], (x, y))
        domain = evaluate(stored, "d")
        check(stored, "active_tag_mappings", i)
        check(domain, "(SELECT * FROM domain_tag_mappings WHERE NOT suppressed) visible", i)
        check(evaluate(domain, applied), "active_tag_mappings_final", i)
        print("""    ASSERT NOT EXISTS (
            WITH expected AS (
                SELECT tag_id,coalesce(s.n,0) storage_count,coalesce(v.n,0) display_count
                FROM (SELECT tag_id,count(*) n FROM active_tag_mappings WHERE tag_domain_id=d GROUP BY 1) s
                FULL JOIN (SELECT tag_id,count(*) n FROM active_tag_mappings_final WHERE tag_domain_id=d GROUP BY 1) v
                USING(tag_id)
            )
            SELECT FROM expected e FULL JOIN (SELECT * FROM tag_counts WHERE tag_domain_id=d) c USING(tag_id)
            WHERE e.storage_count IS DISTINCT FROM c.storage_count OR e.display_count IS DISTINCT FROM c.display_count);
            """)
    print("END; $$; ROLLBACK;")


if __name__ == "__main__":
    for seed in (29, 971, 4273):
        generate(seed, 120)
