import hashlib
from uuid import uuid4

from api_test_helpers import json_response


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
