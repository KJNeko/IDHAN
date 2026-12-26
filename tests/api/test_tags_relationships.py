"""Observe committed graph changes through the public API without retrying reads."""

from concurrent.futures import ThreadPoolExecutor
from graphlib import TopologicalSorter
from random import Random
from threading import Barrier
from uuid import uuid4

import pytest

from api_test_helpers import json_response, make_test_png

FIELDS = {
    "parents": ("child_id", "parent_id", "parents", "children"),
    "siblings": ("older_id", "younger_id", "younger_siblings", "older_siblings"),
    "alias": ("aliased_id", "alias_id", "aliases", "aliased"),
}


def post_edges(client, domain, kind, action, edges):
    source, target, _, _ = FIELDS[kind]
    return client.post(f"/tags/{kind}/{action}", params={"tag_domain_id": domain},
                       json=[{source: a, target: b} for a, b in edges])


def relationships(client, domain, tag):
    return json_response(client.get(f"/tags/{domain}/{tag}/relationships"))


@pytest.fixture
def namespace():
    return f"pytest_{uuid4().hex}"


@pytest.fixture
def relationship_tags(api_client, namespace):
    rows = json_response(api_client.post("/tags/create", json=[
        {"namespace": namespace, "subtag": name} for name in "abcdef"
    ]))
    ids = [row["tag_id"] for row in rows]
    assert len(ids) == len(set(ids)) == 6
    return ids


@pytest.mark.parametrize("kind", FIELDS)
def test_relationship_create_duplicate_and_remove(api_client, isolated_tag_domain, relationship_tags, kind):
    a, b = relationship_tags[:2]
    _, _, forward, reverse = FIELDS[kind]
    for action in ("create", "remove"):
        for _ in range(2):
            response = post_edges(api_client, isolated_tag_domain, kind, action, [(a, b)])
            assert response.status_code == 200, response.text
            assert relationships(api_client, isolated_tag_domain, a)[forward] == ([b] if action == "create" else [])
            assert relationships(api_client, isolated_tag_domain, b)[reverse] == ([a] if action == "create" else [])


def test_relationship_validation_checks_missing_ids_after_cache_hits(api_client, isolated_tag_domain, relationship_tags):
    a, b = relationship_tags[:2]
    missing = 2**31 - 1
    for _ in range(2):
        response = post_edges(api_client, isolated_tag_domain, "parents", "create", [(a, b), (b, missing)])
        assert response.status_code == 404, response.text
        assert str(missing) in response.text
        assert relationships(api_client, isolated_tag_domain, a)["parents"] == []


def resolve(stored, parents, aliases, siblings):
    """Rebuild the expected set from raw edges, independent of insertion order."""

    def canonical(tag):
        seen = set()
        while tag in aliases:
            assert tag not in seen, aliases
            seen.add(tag)
            tag = aliases[tag]
        return tag

    # Compute dependencies first so a suppressed child never contributes a parent.
    direct = {canonical(tag) for tag in stored}
    order = TopologicalSorter()
    for tag in direct:
        order.add(tag)
    children = {}
    older = {}
    for child, parent in parents:
        child, parent = canonical(child), canonical(parent)
        order.add(parent, child)
        children.setdefault(parent, set()).add(child)
    for senior, junior in siblings:
        senior, junior = canonical(senior), canonical(junior)
        order.add(junior, senior)
        older.setdefault(junior, set()).add(senior)

    visible = set()
    for tag in order.static_order():
        # An absent intermediate sibling still connects the two ends.
        seniors = older.setdefault(tag, set())
        for senior in tuple(seniors):
            seniors.update(older[senior])
        if tag in direct or visible.intersection(children.get(tag, ())):
            if visible.isdisjoint(seniors):
                visible.add(tag)
    return visible


class RecordGraph:
    def __init__(self, client, domain, record, ids):
        self.client = client
        self.domain = domain
        self.record = record
        self.ids = dict(zip("abcdef", ids, strict=True))
        self.path = f"/records/{record}/tags"
        self.stored = set()
        self.parents = set()
        self.siblings = set()
        self.aliases = {}

    def mapping_request(self, action, tags):
        return self.client.post(f"{self.path}/{action}", params={"tag_domain_id": self.domain},
                                json=[self.ids[tag] for tag in tags])

    def mapping(self, action, tags):
        response = self.mapping_request(action, tags)
        assert response.status_code == 200, response.text
        if action == "add":
            self.stored.update(tags)
        else:
            self.stored.difference_update(tags)
        self.check_record()

    def edge_request(self, kind, action, edges):
        return post_edges(self.client, self.domain, kind, action,
                          [(self.ids[a], self.ids[b]) for a, b in edges])

    def change(self, kind, action, *edges, status=200):
        response = self.edge_request(kind, action, edges)
        assert response.status_code == status, response.text
        if status == 200:
            for a, b in edges:
                if kind != "alias":
                    pairs = self.parents if kind == "parents" else self.siblings
                    if action == "create":
                        pairs.add((a, b))
                    else:
                        pairs.discard((a, b))
                elif action == "create":
                    self.aliases[a] = b
                elif self.aliases.get(a) == b:
                    del self.aliases[a]
        self.check_record()
        self.check_edges(kind, edges)

    def check_edges(self, kind, edges):
        _, _, forward, reverse = FIELDS[kind]
        expected = {"parents": self.parents, "siblings": self.siblings, "alias": self.aliases.items()}[kind]
        for tag in sorted({tag for edge in edges for tag in edge}):
            row = relationships(self.client, self.domain, self.ids[tag])
            assert sorted(row[forward]) == sorted(self.ids[b] for a, b in expected if a == tag)
            assert sorted(row[reverse]) == sorted(self.ids[a] for a, b in expected if b == tag)

    def check_record(self):
        active = resolve(self.stored, self.parents, self.aliases, self.siblings)
        for suffix, expected in (("/active", active), ("", self.stored)):
            groups = json_response(self.client.get(self.path + suffix))
            actual = [tag for group in groups if group["tag_domain_id"] == self.domain
                      for tag in group["tag_ids"]]
            assert sorted(actual) == sorted(self.ids[tag] for tag in expected), (
                suffix, self.ids, self.stored, self.parents, self.aliases, self.siblings
            )

    def check_search(self, tag):
        active = resolve(self.stored, self.parents, self.aliases, self.siblings)
        for display, expected in (("display", active), ("storage", self.stored)):
            result = json_response(self.client.post("/search", json={
                "tag_ids": [self.ids[tag]], "tag_domains": [self.domain], "display": display,
            }))
            assert result == ([self.record] if tag in expected else []), (tag, display)


@pytest.fixture
def graph(api_client, imported_record, isolated_tag_domain, relationship_tags):
    return RecordGraph(api_client, isolated_tag_domain, imported_record["id"], relationship_tags)


@pytest.mark.parametrize("kind", FIELDS)
def test_batch_cycle_rolls_back_definitions_and_record(graph, kind):
    graph.mapping("add", "a")
    graph.change(kind, "create", "ab")
    graph.change(kind, "create", "bc", "ca", status=409)
    graph.check_search("c")


@pytest.mark.parametrize("kind", FIELDS)
def test_self_edge_rejects_entire_batch(graph, kind):
    graph.mapping("add", "a")
    graph.change(kind, "create", "ab", "cc", status=400)


def test_many_sources_can_share_a_target_and_retarget_independently(graph):
    graph.mapping("add", "ad")
    graph.change("alias", "create", "ab", "db")
    graph.check_search("b")
    graph.change("alias", "create", "ac")
    graph.check_edges("alias", ["db"])
    graph.check_search("b")
    graph.check_search("c")
    graph.change("alias", "remove", "ab")
    graph.change("alias", "remove", "db")
    graph.check_search("b")


def test_retarget_rolls_back_if_later_edge_creates_cycle(graph):
    graph.mapping("add", "a")
    graph.change("alias", "create", "ab")
    graph.change("alias", "create", "ac", "ca", status=409)
    graph.check_edges("alias", ["ab"])


@pytest.mark.parametrize("last", ["alias", "parents"])
def test_effective_cycle_rejected_in_either_order(graph, last):
    graph.mapping("add", "a")
    graph.change("parents", "create", "ab")
    if last == "alias":
        graph.change("parents", "create", "bc")
        graph.change("alias", "create", "ca", status=409)
    else:
        graph.change("alias", "create", "ca")
        graph.change("parents", "create", "bc", status=409)


def test_three_independent_paths_to_grandparent(graph):
    graph.change("parents", "create", "ad", "bd", "cd", "de")
    for tag in "abc":
        graph.mapping("add", tag)
    for tag in "abc":
        graph.mapping("remove", tag)
        graph.check_search("e")


@pytest.mark.parametrize("order", ["ab", "ba"])
@pytest.mark.parametrize("remove", ["ab", "ba"])
def test_direct_and_inherited_support(graph, order, remove):
    graph.change("parents", "create", "ab", "bc")
    for tag in order:
        graph.mapping("add", tag)
    for tag in remove:
        graph.mapping("remove", tag)


def test_diamond_keeps_other_branch_and_retracts_last_path(graph):
    graph.mapping("add", "a")
    graph.change("parents", "create", "ab", "ac", "bd", "cd", "de")
    graph.check_search("e")
    for edge in ("bd", "cd"):
        graph.change("parents", "remove", edge)
        graph.check_search("e")


@pytest.mark.parametrize("target_has_parent", [False, True])
def test_alias_redirects_inherited_tag_and_restores_it(graph, target_has_parent):
    graph.mapping("add", "a")
    graph.change("parents", "create", "ab")
    if target_has_parent:
        graph.change("parents", "create", "cd")
    for action in ("create", "remove"):
        graph.change("alias", action, "bc")
        for tag in "bcd":
            graph.check_search(tag)


@pytest.mark.parametrize("mapping_first", [False, True])
def test_aliased_child_parent_removal(graph, mapping_first):
    graph.change("alias", "create", "ab")
    if mapping_first:
        graph.mapping("add", "b")
    graph.change("parents", "create", "ac")
    if not mapping_first:
        graph.mapping("add", "b")
    graph.change("parents", "remove", "ac")
    graph.check_search("c")


def test_collapsed_edges_retain_independent_support(graph):
    graph.change("alias", "create", "bc")
    graph.change("parents", "create", "ab", "ac")
    graph.mapping("add", "a")
    graph.change("parents", "remove", "ab")
    graph.change("parents", "remove", "ac")


def test_removing_chain_tail_restores_original_target(graph):
    graph.mapping("add", "a")
    graph.change("alias", "create", "ab", "bc")
    graph.check_search("c")
    graph.check_edges("alias", ["ab", "bc"])
    graph.change("alias", "remove", "bc")
    graph.check_search("b")
    graph.check_search("c")


def test_explicit_retarget_survives_chain_split(graph):
    graph.mapping("add", "a")
    graph.change("alias", "create", "ab", "bc")
    graph.change("alias", "create", "ac")
    graph.change("alias", "remove", "bc")
    graph.check_search("b")
    graph.check_search("c")


def test_alias_chain_split(graph):
    graph.mapping("add", "a")
    graph.change("alias", "create", "ab", "bc", "cd")
    graph.change("alias", "remove", "bc")
    graph.change("alias", "remove", "ab")


@pytest.mark.parametrize("kind", FIELDS)
def test_same_record_in_two_domains(graph, api_client, relationship_tags, kind):
    domain = json_response(api_client.post("/tags/domain/create", json={"name": uuid4().hex}))["tag_domain_id"]
    try:
        other = RecordGraph(api_client, domain, graph.record, relationship_tags)
        tags = "ab" if kind == "siblings" else "a"
        graph.mapping("add", tags)
        other.mapping("add", tags)
        graph.change(kind, "create", "ab")
        other.check_edges(kind, ["ab"])
        other.check_record()
        graph.check_search("b")
        other.check_search("b")
    finally:
        json_response(api_client.delete(f"/tags/domain/{domain}/delete"))


def test_oldest_present_sibling_wins(graph):
    # Explicit > questionable > sensitive > safe.
    graph.mapping("add", "abcd")
    graph.change("siblings", "create", "ab", "bc", "cd")
    for tag in "abcd":
        graph.check_search(tag)
    graph.mapping("remove", "bc")
    graph.check_search("d")
    graph.mapping("remove", "a")
    graph.check_search("d")
    graph.mapping("add", "b")
    graph.change("siblings", "remove", "bc")
    graph.check_search("d")


def test_suppressed_child_cannot_be_sole_support_for_parent(graph):
    graph.change("parents", "create", "bc", "cd")
    graph.mapping("add", "ab")
    graph.change("siblings", "create", "ab")
    graph.check_search("d")
    graph.mapping("add", "c")
    graph.check_search("d")
    graph.mapping("remove", "c")
    graph.change("siblings", "remove", "ab")
    graph.check_search("d")


def test_inherited_older_tag_suppresses_aliased_younger_tag(graph):
    graph.change("alias", "create", "dc")
    graph.change("siblings", "create", "bd")
    graph.mapping("add", "ac")
    graph.change("parents", "create", "ab")
    graph.check_search("c")
    graph.change("parents", "remove", "ab")
    graph.check_search("c")


def test_alias_cannot_collapse_sibling_endpoints(graph):
    graph.change("siblings", "create", "ab")
    graph.change("alias", "create", "ab", status=409)


def test_younger_cannot_be_sole_cause_of_its_own_suppression(graph):
    graph.change("siblings", "create", "ab")
    graph.change("parents", "create", "bc", "ca", status=409)


def test_incomparable_older_tags_both_survive(graph):
    graph.mapping("add", "abc")
    graph.change("siblings", "create", "ac", "bc")
    graph.change("siblings", "remove", "ac")
    graph.check_search("c")
    graph.mapping("remove", "b")
    graph.check_search("c")


def test_autocomplete_combined_includes_stored_and_displayed_tags(graph, namespace):
    graph.mapping("add", "ac")
    graph.change("alias", "create", "ab")

    # a is stored only, b is displayed only, and c is both on the same record.
    for mode, expected in (("storage", "ac"), ("display", "bc"), ("combined", "abc")):
        matches = json_response(graph.client.get("/tags/autocomplete", params={
            "tag": f"{namespace}:", "tag_domains": graph.domain,
            "tag_display_type": mode, "include_unused": False,
        }))
        assert {row["tag_id"]: row["count"] for row in matches} == {graph.ids[tag]: 1 for tag in expected}


@pytest.mark.parametrize("paths", [("ab",), ("ab", "cb")], ids=["single", "converging"])
@pytest.mark.parametrize("read", ["info", "autocomplete"])
def test_immediate_unique_record_counts(graph, namespace, paths, read):
    graph.mapping("add", "ac")
    target = graph.ids["b"]
    for action, expected in (("create", 1), ("remove", 0)):
        # Make the count endpoint the very first read after the write.
        response = graph.edge_request("parents", action, paths)
        assert response.status_code == 200, response.text
        if read == "info":
            info = json_response(graph.client.get(f"/tags/{target}/info", params={"tag_domains": graph.domain}))
            assert (info["storage_count"], info["display_count"]) == (0, expected)
        else:
            matches = json_response(graph.client.get("/tags/autocomplete", params={
                "tag": f"{namespace}:b", "tag_domain": graph.domain, "include_unused": False,
            }))
            assert [(row["tag_id"], row["count"]) for row in matches] == ([(target, 1)] if expected else [])


def race(left, right):
    barrier = Barrier(2)

    def send(request):
        barrier.wait(timeout=10)
        return request()

    with ThreadPoolExecutor(max_workers=2) as pool:
        return list(pool.map(send, (left, right)))


def test_concurrent_deletes_with_crossed_storage_and_display_counts(graph):
    # The first writer stores D and displays C. The second stores C and
    # displays D. Separate storage and display passes take opposite locks.
    graph.change("alias", "create", "ac", "bd")
    second = json_response(graph.client.post("/file/import", content=make_test_png(),
                                             headers={"content-type": "application/octet-stream"}))["record_id"]
    params = {"tag_domain_id": graph.domain}

    def edit(action, record, tags):
        return graph.client.post(f"/records/tags/{action}", params=params,
                                 json={"records": [record], "sets": [[graph.ids[tag] for tag in tags]]})

    try:
        for _ in range(5):
            json_response(edit("add", graph.record, "ad"))
            json_response(edit("add", second, "bc"))
            responses = race(lambda: edit("remove", graph.record, "ad"),
                             lambda: edit("remove", second, "bc"))
            for response in responses:
                json_response(response)
            for tag in "abcd":
                info = json_response(graph.client.get(f"/tags/{graph.ids[tag]}/info",
                                                      params={"tag_domains": graph.domain}))
                assert (info["storage_count"], info["display_count"]) == (0, 0)
    finally:
        json_response(graph.client.delete(f"/records/{second}/file"))


@pytest.mark.parametrize("kind", FIELDS)
def test_concurrent_opposing_edges_have_one_winner(graph, kind):
    graph.mapping("add", "a")
    responses = race(lambda: graph.edge_request(kind, "create", ["ab"]),
                     lambda: graph.edge_request(kind, "create", ["ba"]))
    statuses = [response.status_code for response in responses]
    assert sorted(statuses) == [200, 409], [(r.status_code, r.text) for r in responses]
    source, target = ("ab", "ba")[statuses.index(200)]
    if kind == "parents":
        graph.parents.add((source, target))
    elif kind == "siblings":
        graph.siblings.add((source, target))
    else:
        graph.aliases[source] = target
    graph.check_record()
    graph.check_edges(kind, ["ab"])


@pytest.mark.parametrize("kind", FIELDS)
def test_concurrent_mapping_and_relationship(graph, kind):
    graph.change("parents", "create", "bc")
    if kind == "siblings":
        graph.mapping("add", "b")
    for _ in range(5):
        responses = race(lambda: graph.mapping_request("add", "a"),
                         lambda: graph.edge_request(kind, "create", ["ab"]))
        for response in responses:
            assert response.status_code == 200, response.text
        graph.stored.add("a")
        if kind == "parents":
            graph.parents.add(("a", "b"))
        elif kind == "siblings":
            graph.siblings.add(("a", "b"))
        else:
            graph.aliases["a"] = "b"
        graph.check_record()
        graph.check_edges(kind, ["ab"])
        graph.check_search("c")
        graph.change(kind, "remove", "ab")
        graph.mapping("remove", "a")


@pytest.mark.parametrize("seed", [19, 83, 429])
def test_generated_edit_history(graph, seed):
    # Aliases stay within a layer. Parents go strictly upwards, so even
    # alias resolution cannot introduce cycles into these valid histories.
    rng = Random(seed)
    choices = [("mapping", tag) for tag in "abcdef"]
    choices += [("parents", a + b) for a in "ab" for b in "cdef"]
    choices += [("parents", a + b) for a in "cd" for b in "ef"]
    choices += [("siblings", edge) for edge in ("ac", "ce", "bd", "df")]
    choices += [("alias", edge) for edge in ("ab", "cd", "ef")]
    graph.mapping("add", "a")
    for step in range(40):
        kind, item = rng.choice(choices)
        try:
            if kind == "mapping":
                graph.mapping("remove" if item in graph.stored else "add", item)
            else:
                edges = {"parents": graph.parents, "siblings": graph.siblings, "alias": graph.aliases.items()}[kind]
                graph.change(kind, "remove" if tuple(item) in edges else "create", item)
        except AssertionError as error:
            raise AssertionError(f"seed={seed}, step={step}, {kind} {item}") from error


@pytest.mark.parametrize("kind", FIELDS)
def test_invalid_removal_leaves_valid_prefix_intact(graph, kind):
    graph.mapping("add", "a")
    graph.change(kind, "create", "ab")
    response = post_edges(graph.client, graph.domain, kind, "remove",
                          [(graph.ids["a"], graph.ids["b"]), (graph.ids["c"], 0)])
    assert response.status_code == 400, response.text
    graph.check_record()
    graph.check_edges(kind, ["ab"])


def test_batch_reader_never_observes_partial_chain(graph):
    graph.mapping("add", "a")
    edges = ["ab", "bc", "cd", "de", "ef"]
    before = [graph.ids["a"]]
    after = sorted(graph.ids.values())

    def write():
        for _ in range(5):
            for action in ("create", "remove"):
                response = graph.edge_request("parents", action, edges)
                assert response.status_code == 200, response.text

    def read():
        for _ in range(30):
            groups = json_response(graph.client.get(graph.path + "/active"))
            tags = sorted(tag for group in groups if group["tag_domain_id"] == graph.domain
                          for tag in group["tag_ids"])
            assert tags in (before, after)

    race(write, read)
    graph.check_record()
    graph.check_edges("parents", edges)


def test_alias_batch_last_target_and_repeated_removal(graph):
    graph.mapping("add", "ab")
    graph.change("alias", "create", "ac", "bc", "ad", "ad")
    graph.check_search("c")
    graph.check_search("d")
    graph.change("alias", "remove", "ac", "bc", "bc")
    graph.check_search("c")
    graph.check_search("d")


def test_alias_batch_reorients_a_chain(graph):
    graph.mapping("add", "b")
    graph.change("alias", "create", "ab")
    # Both rows must be evaluated together. The first pair alone would cycle.
    graph.change("alias", "create", "ba", "ac")
    graph.check_search("c")


def test_alias_changes_both_sides_of_sibling_and_parent_paths(graph):
    graph.mapping("add", "ab")
    graph.change("parents", "create", "cd", "de", "fe")
    graph.change("siblings", "create", "fc")
    graph.change("alias", "create", "ac", "bf")
    for tag in "cdef":
        graph.check_search(tag)
    graph.change("alias", "remove", "bf")
    for tag in "cdef":
        graph.check_search(tag)


def test_suppressed_origin_cannot_supply_an_older_sibling(graph):
    graph.mapping("add", "abc")
    graph.change("parents", "create", "bd")
    graph.change("siblings", "create", "ab", "dc")
    graph.check_search("c")
    graph.mapping("remove", "a")
    graph.check_search("c")


def test_aliased_senior_suppresses_through_absent_sibling(graph):
    graph.mapping("add", "ad")
    graph.change("alias", "create", "ab")
    graph.change("siblings", "create", "bc", "cd")
    graph.check_search("d")
    graph.change("alias", "remove", "ab")
    graph.check_search("d")


def test_alias_cycle_reports_closed_loop_without_incoming_prefix(graph, namespace):
    graph.change("alias", "create", "ab", "bc", "cd")
    response = graph.edge_request("alias", "create", ["db"])
    assert response.status_code == 409, response.text
    error = response.json()["error"]
    assert "Error adding aliases" in error
    assert f"domain {graph.domain}" in error
    assert f'"{namespace}:a"' not in error
    for rotation in ("bcdb", "cdbc", "dbcd"):
        path = " -[alias]-> ".join(f'#{graph.ids[t]} "{namespace}:{t}"' for t in rotation)
        if path in error:
            break
    else:
        pytest.fail(error)
    graph.check_edges("alias", ["ab", "bc", "cd", "db"])


def test_mixed_cycle_reports_each_directed_hop(graph, namespace):
    graph.change("parents", "create", "ab", "ad")
    graph.change("siblings", "create", "bc")
    response = graph.edge_request("parents", "create", ["ca"])
    assert response.status_code == 409, response.text
    error = response.json()["error"]
    a, b, c = [f'#{graph.ids[t]} "{namespace}:{t}"' for t in "abc"]
    assert f"{c} -[child-to-parent]-> {a} -[child-to-parent]-> {b} -[older-to-younger]-> {c}" in error
    graph.check_edges("parents", ["ab", "ad", "ca"])


@pytest.mark.parametrize("kind,relation", [("parents", "child-to-parent"), ("siblings", "older-to-younger")])
def test_collapsed_edge_reports_stored_pair_and_alias_chains(graph, namespace, kind, relation):
    graph.change(kind, "create", "ad")
    graph.change("alias", "create", "ab", "bc")
    response = graph.edge_request("alias", "create", ["dc"])
    assert response.status_code == 409, response.text
    error = response.json()["error"]
    a, b, c, d = [f'#{graph.ids[t]} "{namespace}:{t}"' for t in "abcd"]
    assert f"{c} -[{relation}]-> {c}" in error
    assert f"stored {relation} (#{graph.ids['a']} -> #{graph.ids['d']})" in error
    assert f"[{a} -[alias]-> {b} -[alias]-> {c}] -> [{d} -[alias]-> {c}]" in error
    graph.check_edges("alias", ["ab", "bc", "dc"])


def test_verbose_resolved_origins(graph):
    graph.mapping("add", "ab")
    graph.change("alias", "create", "ac", "bc")
    graph.change("parents", "create", "cd", "de")

    def provenance():
        response = graph.client.get(f"{graph.path}/active/verbose")
        assert response.status_code == 200, response.text
        return {row["tag_id"]: row for row in response.json() if row["tag_domain_id"] == graph.domain}

    rows = provenance()
    assert set(rows) == {graph.ids[k] for k in "cde"}
    assert not rows[graph.ids["c"]]["explicit"]
    assert set(rows[graph.ids["c"]]["aliased_from"]) == {graph.ids[k] for k in "ab"}
    assert rows[graph.ids["d"]]["inherited_from"] == [graph.ids["c"]]
    assert rows[graph.ids["e"]]["inherited_from"] == [graph.ids["d"]]
    graph.change("siblings", "create", "cd")
    assert set(provenance()) == {graph.ids["c"]}


def test_relationship_preview(graph):
    graph.change("alias", "create", "ab")
    graph.change("parents", "create", "bc")
    graph.change("siblings", "create", "cd")
    a, b, c, d = (graph.ids[t] for t in "abcd")
    params = {"tag_domain_id": graph.domain}
    sets = json_response(graph.client.get("/tags/relationships/sets", params=params))
    assert not any(s["subscribed"] for s in sets)

    def preview(ids, **options):
        return graph.client.get("/tags/relationships/preview", params={**params, "tag_ids": ids, **options})

    direct = json_response(preview([b], inspect=True))
    assert {(s["kind"], s["tag_id"], s["related_id"], s["set_id"]) for s in direct} == {
        ("alias", a, b, 0), ("parent", b, c, 0)
    }
    steps = json_response(preview([a, d]))
    assert {s["tag_id"] for s in steps if s["kind"] == "visible"} == {b, c}
    assert {s["tag_id"] for s in steps if s["kind"] == "removed"} == {d}
    assert preview([a, b], inspect=True).status_code == 400
    assert preview([a] * 65).status_code == 400
    assert preview([a], set_ids=[2147483647]).status_code == 404
    graph.check_edges("alias", ["ab"])


def test_relationship_inspection_pages(api_client, isolated_tag_domain, namespace):
    rows = json_response(api_client.post("/tags/create", json=[
        {"namespace": namespace, "subtag": str(i)} for i in range(503)
    ]))
    parent, *children = [row["tag_id"] for row in rows]
    response = post_edges(api_client, isolated_tag_domain, "parents", "create",
                          [(child, parent) for child in children])
    assert response.status_code == 200, response.text
    params = {"tag_domain_id": isolated_tag_domain, "tag_ids": [parent], "inspect": True}
    path = "/tags/relationships/preview"
    first = json_response(api_client.get(path, params=params))
    second = json_response(api_client.get(path, params={**params, "offset": 500}))
    assert len(first) == 501 and len(second) == 2
    assert first[-1] == second[0]
    assert [step["tag_id"] for step in first[:500] + second] == sorted(children)
    assert api_client.get(path, params={**params, "offset": -1}).status_code == 400


def test_bulk_metadata_deduplicates_shared_tag_text(api_client, graph, namespace, record):
    tags = json_response(api_client.post("/tags/create", json=[
        {"namespace": namespace, "subtag": "x:y"},
        {"namespace": f"{namespace}:x", "subtag": "y"},
    ]))
    ids = [tag["tag_id"] for tag in tags]
    assert ids[0] != ids[1]
    json_response(api_client.post(f"{graph.path}/add", params={"tag_domain_id": graph.domain}, json=ids))
    batch = json_response(api_client.post("/records/metadata", json={
        "record_ids": [graph.record, record["id"], graph.record],
    }))
    expected = json_response(api_client.get(f"/records/{graph.record}/info"))["tags"]
    assert [tag["text"] for tag in expected] == [f"{namespace}:x:y"]
    assert [row["tags"] for row in batch["records"]] == [expected, [], expected]


def test_cross_domain_search_uses_exact_display_tags(api_client, graph, namespace, record):
    other = json_response(api_client.post("/tags/domain/create", json={"name": f"api_{uuid4().hex}"}))["tag_domain_id"]
    try:
        graph.mapping("add", "ad")
        graph.change("alias", "create", "ab")
        json_response(api_client.post(f"{graph.path}/add", params={"tag_domain_id": other},
                                      json=[graph.ids["b"], graph.ids["c"]]))

        batch = json_response(api_client.post("/records/metadata", json={"record_ids": [record["id"], graph.record]}))
        expected = json_response(api_client.get(f"/records/{graph.record}/info"))["tags"]
        assert [tag["text"] for tag in expected].count(f"{namespace}:b") == 2
        assert [row["tags"] for row in batch["records"]] == [[], expected]

        def search(tags, **options):
            body = {"tags": [("-" if t.startswith("-") else "") + f"{namespace}:{t[-1]}" for t in tags],
                    "tag_domains": [graph.domain, other], **options}
            return json_response(api_client.post("/search", json=body))

        assert search(["b", "c"]) == [graph.record]
        assert search(["c", "d"]) == [graph.record]
        assert search(["c", "d"], tag_domains=[other]) == []
        assert search(["d", "-c"]) == []
        assert search(["a", "c"]) == []
        assert search(["a", "c"], display="storage") == [graph.record]
        assert search(["b", "-c"]) == []
        assert search(["b"], tag_domains=[graph.domain]) == [graph.record]
        assert search(["b", "c"], tag_domains=[graph.domain]) == []
        assert search(["b", "c"], limit=1, offset=1) == []
        assert search(["b", "c"], tag_domains=[], sort={"by": "filesize"}) == [graph.record]
    finally:
        json_response(api_client.delete(f"/tags/domain/{other}/delete"))


SET_PATH = "/tags/relationships/sets"


@pytest.fixture
def shared_sets(api_client, isolated_tag_domain):
    ids = []
    try:
        for _ in range(2):
            name = uuid4().hex
            row = json_response(api_client.post(f"{SET_PATH}/create", json={"name": name}))
            ids.append(row["set_id"])
            assert row["name"] == name
        yield ids
    finally:
        if ids:
            json_response(api_client.post(f"/tags/domain/{isolated_tag_domain}/sets/remove", json={"set_ids": ids}))
            for i in ids:
                json_response(api_client.delete(f"{SET_PATH}/{i}/delete"))


def applied_sets(client, domain):
    sets = json_response(client.get(SET_PATH, params={"tag_domain_id": domain}))
    assert all(row["applied"] == row["subscribed"] for row in sets)
    return {row["set_id"] for row in sets if row["applied"]}


def test_relationship_set_management(api_client, isolated_tag_domain, shared_sets):
    first, second = shared_sets
    path = f"/tags/domain/{isolated_tag_domain}/sets"
    assert not applied_sets(api_client, isolated_tag_domain)
    name = uuid4().hex
    renamed = json_response(api_client.post(f"{SET_PATH}/{first}/rename", json={"name": name}))
    assert renamed == {"name": name, "set_id": first}
    assert renamed.items() <= next(
        row for row in json_response(api_client.get(SET_PATH)) if row["set_id"] == first).items()
    assert api_client.post(f"{SET_PATH}/{second}/rename", json={"name": name}).status_code == 409
    assert api_client.post(f"{SET_PATH}/create", json={"name": name}).status_code == 409
    assert api_client.post(f"{SET_PATH}/create", json={"name": "   "}).status_code == 400
    for ids in ([], [0], [-1], ["bad"], [first] * 129):
        assert api_client.post(f"{path}/add", json={"set_ids": ids}).status_code == 400
    missing = 2 ** 31 - 1
    assert api_client.post(f"{path}/add", json={"set_ids": [first, missing]}).status_code == 404
    assert not applied_sets(api_client, isolated_tag_domain)
    for _ in range(2):
        json_response(api_client.post(f"{path}/add", json={"set_ids": [first, first, second]}))
    assert applied_sets(api_client, isolated_tag_domain) == set(shared_sets)
    assert api_client.delete(f"{SET_PATH}/{first}/delete").status_code == 409
    for _ in range(2):
        json_response(api_client.post(f"{path}/remove", json={"set_ids": [first]}))
    assert applied_sets(api_client, isolated_tag_domain) == {second}


def set_edge(graph, owner, kind, pair, action="create"):
    source, target, *_ = FIELDS[kind]
    return graph.client.post(f"/tags/{kind}/{action}", params={"set_id": owner},
                             json=[{source: graph.ids[pair[0]], target: graph.ids[pair[1]]}])


@pytest.mark.parametrize("kind", FIELDS)
def test_set_edge_isolation_and_validation(graph, shared_sets, kind):
    first, other = shared_sets
    client = graph.client
    source, target, forward, reverse = FIELDS[kind]
    a, b = graph.ids["a"], graph.ids["b"]
    for params, status in [({}, 400), ({"set_id": first, "tag_domain_id": graph.domain}, 400),
                           ({"set_id": 0}, 400), ({"set_id": 2 ** 31 - 1}, 404)]:
        response = client.post(f"/tags/{kind}/create", params=params, json=[{source: a, target: b}])
        assert response.status_code == status, response.text

    def read(owner, tag):
        return json_response(client.get(f"{SET_PATH}/{owner}/tags/{tag}"))

    json_response(set_edge(graph, first, kind, "ab"))
    assert read(first, a)[forward] == [b]
    assert read(first, b)[reverse] == [a]
    assert not read(other, a)[forward]
    assert not relationships(client, graph.domain, a)[forward]
    json_response(client.post(f"/tags/domain/{graph.domain}/sets/add", json={"set_ids": [first]}))
    assert relationships(client, graph.domain, a)[forward] == [b]
    local = json_response(client.get(f"/tags/{graph.domain}/{a}/relationships", params={"domain_only": True}))
    assert not local[forward]
    json_response(set_edge(graph, first, kind, "ab", "remove"))
    assert not relationships(client, graph.domain, a)[forward]


def test_set_assignment_and_edits_publish_or_rollback(graph, shared_sets):
    first, second = shared_sets
    graph.mapping("add", "ae")
    graph.change("alias", "create", "ab")
    json_response(set_edge(graph, first, "alias", "ba"))
    json_response(set_edge(graph, second, "alias", "ab"))
    path = f"/tags/domain/{graph.domain}/sets"

    def visible():
        groups = json_response(graph.client.get(graph.path + "/active"))
        return {tag for row in groups if row["tag_domain_id"] == graph.domain for tag in row["tag_ids"]}

    a, b, c, d, e = [graph.ids[t] for t in "abcde"]
    assert graph.client.post(path + "/add", json={"set_ids": shared_sets}).status_code == 409
    assert not applied_sets(graph.client, graph.domain)
    assert visible() == {b, e}
    json_response(set_edge(graph, second, "alias", "ab", "remove"))
    json_response(set_edge(graph, second, "parents", "ac"))
    json_response(graph.client.post(path + "/add", json={"set_ids": shared_sets}))
    assert visible() == {a, c, e}
    assert set_edge(graph, second, "alias", "bd").status_code == 409
    assert visible() == {a, c, e}
    json_response(set_edge(graph, first, "siblings", "ec"))
    assert visible() == {a, e}
    json_response(set_edge(graph, first, "alias", "bd"))
    assert visible() == {d, e}
    for display, tag in (("display", d), ("storage", a)):
        result = json_response(graph.client.post("/search", json={
            "tag_domains": [graph.domain], "tag_ids": [tag], "display": display,
        }))
        assert result == [graph.record]
    json_response(graph.client.post(path + "/remove", json={"set_ids": shared_sets}))
    graph.check_record()


def test_concurrent_incompatible_assignments_have_one_winner(graph, shared_sets):
    first, second = shared_sets
    json_response(set_edge(graph, first, "alias", "ab"))
    json_response(set_edge(graph, second, "alias", "ba"))

    def apply(owner):
        return graph.client.post(f"/tags/domain/{graph.domain}/sets/add", json={"set_ids": [owner]})

    results = race(lambda: apply(first), lambda: apply(second))
    statuses = [response.status_code for response in results]
    assert sorted(statuses) == [200, 409], [response.text for response in results]
    assert applied_sets(graph.client, graph.domain) == {shared_sets[statuses.index(200)]}


def test_deleting_set_during_assignment_preserves_consistency(graph):
    client = graph.client
    owner = json_response(client.post(f"{SET_PATH}/create", json={"name": uuid4().hex}))["set_id"]
    url = f"{SET_PATH}/{owner}/delete"
    assignment = f"/tags/domain/{graph.domain}/sets"
    body = {"set_ids": [owner]}
    added, deleted = race(lambda: client.post(assignment + "/add", json=body), lambda: client.delete(url))
    assert (added.status_code, deleted.status_code) in {(200, 409), (404, 200)}, (added.text, deleted.text)
    assert (owner in applied_sets(client, graph.domain)) == (added.status_code == 200)
    if added.status_code == 200:
        json_response(client.post(assignment + "/remove", json=body))
        json_response(client.delete(url))
    assert client.delete(url).status_code == 404
