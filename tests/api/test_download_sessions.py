from uuid import uuid4

from api_test_helpers import json_response


def test_download_session_mutations_are_visible_on_the_next_request(api_client):
    name = f"api-download-{uuid4().hex}"
    created = json_response(api_client.post("/download/session", json={"name": name}))
    session_id = created["id"]
    path = f"/download/session/{session_id}"
    url = "https://download-fixture.invalid/example"

    try:
        assert created["name"] == name
        assert not created["is_subscription"]
        assert any(session["id"] == session_id for session in json_response(api_client.get("/download/session")))

        duplicate_name = api_client.post("/download/session", json={"name": name.upper()})
        assert duplicate_name.status_code == 409

        invalid_batch = api_client.post(f"{path}/urls", json={"urls": [url, "invalid"]})
        assert invalid_batch.status_code == 400
        assert json_response(api_client.get(path))["urls"] == []

        added = json_response(api_client.post(f"{path}/urls", json={"urls": [url, url]}))
        assert added["queued"] == 1
        status = json_response(api_client.get(path))
        assert len(status["urls"]) == 1
        assert status["urls"][0]["url"] == url
        assert status["urls"][0]["imports"] == []
    finally:
        assert api_client.delete(path).status_code == 204

    assert api_client.get(path).status_code == 404
