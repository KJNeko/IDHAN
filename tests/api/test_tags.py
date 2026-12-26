"""Tag identity, normalization, lookup and request atomicity."""

from concurrent.futures import ThreadPoolExecutor
from threading import Barrier
from uuid import uuid4

import pytest

from api_test_helpers import json_response


def create_ids(client, pairs):
    rows = json_response(client.post("/tags/create", json=pairs))
    assert len(rows) == len(pairs)
    ids = [row["tag_id"] for row in rows]
    assert all(type(value) is int and value > 0 for value in ids)
    return ids


def text(pair):
    return f"{pair['namespace']}:{pair['subtag']}"


def lookup(client, query):
    return json_response(client.get("/tags/search", params={"tag": query}))


@pytest.fixture
def tag_pair():
    return {"namespace": f"pytest_{uuid4().hex}", "subtag": "sample"}


@pytest.fixture
def created_tag(api_client, tag_pair):
    return create_ids(api_client, [tag_pair])[0]


def test_create_and_read_tag(api_client, tag_pair, created_tag):
    info = json_response(api_client.get(f"/tags/{created_tag}/info"))
    assert info["tag_id"] == created_tag
    assert info["namespace"]["text"] == tag_pair["namespace"]
    assert info["subtag"]["text"] == tag_pair["subtag"]
    assert (info["storage_count"], info["display_count"]) == (0, 0)


def test_creating_existing_tag_returns_same_id(api_client, tag_pair, created_tag):
    assert create_ids(api_client, [tag_pair]) == [created_tag]


def test_search_existing_tag(api_client, tag_pair, created_tag):
    for query in (text(tag_pair), text(tag_pair).upper()):
        assert lookup(api_client, query) == {"found": True, "tag_id": created_tag}


def test_batch_lookup_skips_missing_tags(api_client, tag_pair, created_tag):
    missing = {**tag_pair, "subtag": "unused"}
    other = {**tag_pair, "namespace": tag_pair["namespace"] + "_unused"}
    folded = {key: value.upper() for key, value in tag_pair.items()}
    pairs = [missing, tag_pair, other, folded, missing]

    assert json_response(api_client.post("/tags/lookup", json=pairs)) == [0, created_tag, 0, created_tag, 0]
    for pair in (missing, other):
        assert lookup(api_client, text(pair)) == {"found": False}

    added, = create_ids(api_client, [missing])
    assert json_response(api_client.post("/tags/lookup", json=[missing])) == [added]


def test_search_missing_tag(api_client, tag_pair):
    assert lookup(api_client, text(tag_pair)) == {"found": False}


@pytest.mark.parametrize("namespace,subtag", [
    ("", ":bare:tag"), ("", "bare:tag"), ("straße:art", "light:blue"), ("artist", ":blue:"),
])
def test_exact_lookup_with_colons(api_client, namespace, subtag):
    pair = {"namespace": namespace, "subtag": f"{subtag}_{uuid4().hex}"}
    tag_id, = create_ids(api_client, [pair])
    query = text(pair) if namespace else pair["subtag"]
    assert lookup(api_client, query.upper()) == {"found": True, "tag_id": tag_id}


def test_exact_lookup_prefers_lowest_id_for_ambiguous_text(api_client):
    prefix = uuid4().hex
    query = f"{prefix}:art:blue"
    ids = create_ids(api_client, [
        {"namespace": prefix, "subtag": "art:blue"},
        {"namespace": f"{prefix}:art", "subtag": "blue"},
        {"namespace": "", "subtag": query},
    ])
    assert len(set(ids)) == 3
    assert lookup(api_client, query) == {"found": True, "tag_id": min(ids)}


@pytest.mark.parametrize("first,second", [
    ("Example", "example"), ("café", "cafe\u0301"), ("CAFÉ", "café"),
    ("straße", "STRASSE"), ("σοφος", "ΣΟΦΟΣ"), ("ǰ", "J\u030c"),
], ids=["ascii", "composition", "accent", "sharp-s", "final-sigma", "decomposition"])
def test_normalized_tags_share_id(api_client, first, second):
    namespace = f"pytest_{uuid4().hex}"
    pairs = [{"namespace": namespace.upper(), "subtag": first},
             {"namespace": namespace, "subtag": second}]
    left, right = create_ids(api_client, pairs)
    assert left == right
    for pair in pairs:
        assert lookup(api_client, text(pair)) == {"found": True, "tag_id": left}


def test_batch_preserves_order_and_duplicates(api_client, tag_pair):
    other = {**tag_pair, "subtag": tag_pair["subtag"] + "_other"}
    separate = {**tag_pair, "namespace": tag_pair["namespace"] + "_other"}
    pairs = [tag_pair, other, separate, tag_pair]
    ids = create_ids(api_client, pairs)
    assert ids[0] == ids[-1]
    assert len(set(ids)) == 3
    for pair, tag_id in zip(pairs, ids, strict=True):
        assert lookup(api_client, text(pair)) == {"found": True, "tag_id": tag_id}

    new = {**tag_pair, "subtag": "new"}
    mixed = create_ids(api_client, [other, new, tag_pair, new, other])
    assert mixed[1] not in ids
    assert mixed == [ids[1], mixed[1], ids[0], mixed[1], ids[1]]


def test_shared_tags_preserve_record_sets(api_client, record, imported_record, isolated_tag_domain,
                                          tag_pair, created_tag):
    first, second = record["id"], imported_record["id"]
    info = json_response(api_client.get(f"/tags/{created_tag}/info"))
    numeric = {"namespace": info["namespace"]["id"], "subtag": "numeric"}
    shared = {**tag_pair, "subtag": "shared"}
    other = {**tag_pair, "subtag": "other"}
    batch = {"records": [first, first, second],
             "sets": [[shared, numeric, created_tag, shared], [], [other, numeric, text(shared)]]}
    json_response(api_client.post("/records/tags/add", params={"tag_domain_id": isolated_tag_domain}, json=batch))

    def tags(record_id):
        groups = json_response(api_client.get(f"/records/{record_id}/tags"))
        return {tag for group in groups if group["tag_domain_id"] == isolated_tag_domain
                for tag in group["tag_ids"]}

    common = {lookup(api_client, text(shared))["tag_id"],
              lookup(api_client, f"{tag_pair['namespace']}:numeric")["tag_id"]}
    assert tags(first) == common | {created_tag}
    assert tags(second) == common | {lookup(api_client, text(other))["tag_id"]}


@pytest.mark.parametrize("invalid", [
    {"subtag": "x"}, {"namespace": "x"},
    {"namespace": 123, "subtag": "x"}, {"namespace": "x", "subtag": 123},
], ids=["missing-namespace", "missing-subtag", "numeric-namespace", "numeric-subtag"])
def test_invalid_batch_is_atomic(api_client, tag_pair, invalid):
    last = {**tag_pair, "subtag": "last"}
    response = api_client.post("/tags/create", json=[tag_pair, invalid, last])
    assert response.status_code == 400, response.text
    for pair in (tag_pair, last):
        assert lookup(api_client, text(pair)) == {"found": False}


def test_create_requires_array(api_client, tag_pair):
    response = api_client.post("/tags/create", json=tag_pair)
    assert response.status_code == 400, response.text
    assert lookup(api_client, text(tag_pair)) == {"found": False}


def test_concurrent_creation_returns_one_id(api_client, tag_pair):
    barrier = Barrier(4)

    def create(index):
        pair = tag_pair if index % 2 else {key: value.upper() for key, value in tag_pair.items()}
        barrier.wait(timeout=10)
        return create_ids(api_client, [pair])[0]

    with ThreadPoolExecutor(max_workers=4) as executor:
        ids = list(executor.map(create, range(4)))
    assert len(set(ids)) == 1
    assert lookup(api_client, text(tag_pair)) == {"found": True, "tag_id": ids[0]}


def test_autocomplete_includes_unused_tag(api_client, tag_pair, created_tag):
    query = text(tag_pair)
    for include in (True, False):
        matches = json_response(api_client.get("/tags/autocomplete", params={
            "tag": query, "limit": 1, "include_unused": include,
        }))
        actual = [(row["tag_id"], row["tag_text"], row["count"]) for row in matches]
        assert actual == ([(created_tag, query, 0)] if include else [])


def test_autocomplete_limit(api_client):
    response = api_client.get("/tags/autocomplete", params={"tag": "pytest", "limit": 257})
    assert response.status_code == 400, response.text


def test_numeric_batch_preserves_record_tag_pairs(api_client, record, imported_record, isolated_tag_domain):
    namespace = uuid4().hex
    a, b, c, shared = create_ids(api_client, [{"namespace": namespace, "subtag": tag} for tag in "abcd"])
    first, second = record["id"], imported_record["id"]
    params = {"tag_domain_id": isolated_tag_domain}

    def tags(record_id):
        groups = json_response(api_client.get(f"/records/{record_id}/tags"))
        return {tag for group in groups if group["tag_domain_id"] == isolated_tag_domain
                for tag in group["tag_ids"]}

    invalid = {"records": [first, second], "tags": [shared], "sets": [[a], [b, 0]]}
    response = api_client.post("/records/tags/add", params=params, json=invalid)
    assert response.status_code == 400, response.text
    assert tags(first) == tags(second) == set()

    batch = {"records": [first, first, second, first], "tags": [shared, shared],
             "sets": [[b, a, b], [], [c, c], [b]]}
    json_response(api_client.post("/records/tags/add", params=params, json=batch))
    assert tags(first) == {a, b, shared}
    assert tags(second) == {c, shared}


@pytest.mark.parametrize("numeric_shared", [True, False])
def test_batch_selects_numeric_and_mixed_inputs_independently(
        api_client, record, imported_record, isolated_tag_domain, numeric_shared):
    namespace = uuid4().hex
    pairs = [{"namespace": namespace, "subtag": tag} for tag in "abc"]
    a, b, c = create_ids(api_client, pairs)
    first, second = record["id"], imported_record["id"]
    batch = {"records": [first, second],
             "tags": [a] if numeric_shared else [text(pairs[0])],
             "sets": [[b], [c, text(pairs[2])]] if numeric_shared else [[b], [c, c]]}

    params = {"tag_domain_id": isolated_tag_domain}
    json_response(api_client.post("/records/tags/add", params=params, json=batch))
    for record_id, expected in [(first, {a, b}), (second, {a, c})]:
        groups = json_response(api_client.get(f"/records/{record_id}/tags"))
        assert {tag for group in groups if group["tag_domain_id"] == isolated_tag_domain
                for tag in group["tag_ids"]} == expected


def test_batch_removal_preserves_record_tag_pairs(api_client, record, imported_record, isolated_tag_domain):
    namespace = uuid4().hex
    a, b, c = create_ids(api_client, [{"namespace": namespace, "subtag": tag} for tag in "abc"])
    first, second = imported_record["id"], record["id"]
    params = {"tag_domain_id": isolated_tag_domain}

    def tags(record_id, suffix=""):
        groups = json_response(api_client.get(f"/records/{record_id}/tags{suffix}"))
        return {tag for group in groups if group["tag_domain_id"] == isolated_tag_domain
                for tag in group["tag_ids"]}

    for record_id in (first, second):
        json_response(api_client.post(f"/records/{record_id}/tags/add", params=params, json=[a, b, c]))

    # An invalid final pair must leave even the valid prefix untouched.
    response = api_client.post("/records/tags/remove", params=params,
                               json={"records": [first, second], "sets": [[a], [0]]})
    assert response.status_code == 400, response.text
    assert tags(first) == tags(second) == {a, b, c}

    # An empty set still consumes its record. Duplicates and retries are harmless.
    batch = {"records": [first, first, second, first], "sets": [[a, a], [], [b], [c]]}
    for payload in (batch, batch, {"records": [first, second], "sets": [[], []]}):
        json_response(api_client.post("/records/tags/remove", params=params, json=payload))
        assert tags(first) == tags(first, "/active") == {b}
        assert tags(second) == {a, c}
