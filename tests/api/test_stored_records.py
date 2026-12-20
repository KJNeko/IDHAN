import hashlib
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier
from uuid import uuid4

from api_test_helpers import json_response


def test_concurrent_record_creation_preserves_batch_order(api_client):
    first, second = [hashlib.sha256(uuid4().bytes).hexdigest() for _ in range(2)]
    barrier = Barrier(4)

    def create(hashes):
        barrier.wait(timeout=10)
        return json_response(api_client.post("/records/create", json={"sha256": hashes}))

    with ThreadPoolExecutor(max_workers=4) as executor:
        a, b, forward, reverse = executor.map(create, [
            first, second, [first, second, first], [second, first],
        ])

    assert a["record_id"] != b["record_id"]
    assert forward == [a["record_id"], b["record_id"], a["record_id"]]
    assert reverse == [b["record_id"], a["record_id"]]


def test_lookup_includes_metadata_without_creating_records(api_client, record):
    unknown = hashlib.sha256(uuid4().bytes).hexdigest()
    hashes = [record["sha256"], unknown, record["sha256"].upper()]

    ids = json_response(api_client.post("/records/lookup", json={"sha256": hashes}))

    assert ids == [record["id"], 0, record["id"]]
    assert not json_response(api_client.get("/records/search", params={"sha256": unknown}))["found"]


def test_stored_records_preserves_positions_without_creating_records(api_client, record, imported_record):
    unknown = hashlib.sha256(uuid4().bytes).hexdigest()
    stored = imported_record["sha256"]
    hashes = [unknown, stored, record["sha256"], stored.upper()]

    ids = json_response(api_client.post("/records/stored", json={"sha256": hashes}))

    assert ids == [0, imported_record["id"], 0, imported_record["id"]]
    assert not json_response(api_client.get("/records/search", params={"sha256": unknown}))["found"]


def test_stored_records_rejects_invalid_hash(api_client):
    response = api_client.post("/records/stored", json={"sha256": ["z" * 64]})
    assert response.status_code == 400


def test_storage_search_tracks_explicit_mapping(api_client, searchable_record):
    record_id = searchable_record["id"]
    domain = searchable_record["domain_id"]
    tag = searchable_record["tag_id"]

    def matches():
        return json_response(api_client.post("/search", json={
            "tag_ids": [tag], "tag_domains": [domain], "display": "storage",
        }))

    assert matches() == [record_id]
    json_response(api_client.post(f"/records/{record_id}/tags/remove", params={"tag_domain_id": domain}, json=[tag]))
    assert matches() == []


def test_search_only_returns_ids(api_client, searchable_record):
    body = {"tag_ids": [searchable_record["tag_id"]]}
    expected = [searchable_record["id"]]
    assert json_response(api_client.post("/search", json=body)) == expected
    assert json_response(api_client.get("/search", params=body)) == expected
    assert json_response(api_client.post("/search", json={**body, "offset": 1})) == []


def test_search_rejects_response_options(api_client):
    for key in ("return_ids", "return_hashes", "return_metadata", "return_tag_counts", "debug", "return"):
        params = {key: "true"}
        assert api_client.get("/search", params=params).status_code == 400
        assert api_client.post("/search", params=params, json={}).status_code == 400
        assert api_client.post("/search", json={key: ["ids"] if key == "return" else True}).status_code == 400


def test_bulk_metadata_matches_single_records(api_client, record, searchable_record):
    stored = searchable_record["id"]
    bare = record["id"]
    missing = list(range(2147483647, 2147483637, -1))
    ids = [stored, *missing, bare, missing[0], stored, bare]

    batch = json_response(api_client.post("/records/metadata", json={"record_ids": ids}))
    stored_info = json_response(api_client.get(f"/records/{stored}/info"))
    bare_info = json_response(api_client.get(f"/records/{bare}/info"))
    assert stored_info["hashes"]["sha256"] == searchable_record["sha256"]
    assert stored_info["size"] == len(searchable_record["bytes"])
    assert bare_info["hashes"]["sha256"] == record["sha256"]
    assert batch["records"] == [stored_info, bare_info, stored_info, bare_info]
    assert batch["missing"] == [*missing, missing[0]]


def test_bulk_metadata_bounds(api_client, record):
    def fetch(count):
        return api_client.post("/records/metadata", json={"record_ids": [record["id"]] * count})

    assert json_response(fetch(0)) == {"records": [], "missing": []}
    info = json_response(api_client.get(f"/records/{record['id']}/info"))
    assert json_response(fetch(1000)) == {"records": [info] * 1000, "missing": []}
    assert fetch(1001).status_code == 400
