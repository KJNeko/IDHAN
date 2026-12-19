"""Process-local cache accounting and optional disk usage."""

import pytest

from api_test_helpers import json_response


def assert_hit_rate(stats):
    lookups = stats["hits"] + stats["misses"]
    if lookups:
        assert stats["hit_rate"] == pytest.approx(stats["hits"] / lookups)
    else:
        assert stats["hit_rate"] is None


def test_cache_stats(api_client, record):
    response = api_client.get("/stats/cache")
    stats = json_response(response)
    assert "no-store" in response.headers["cache-control"]
    caches = stats["caches"]
    assert {"record_ids", "record_exists", "tag_ids", "tag_names", "tag_domains",
            "tag_exists", "tag_metadata", "namespaces"} <= caches.keys()
    for cache in caches.values():
        assert cache["enabled"] == (cache["capacity_bytes"] > 0)
        assert 0 <= cache["used_bytes"] <= cache["capacity_bytes"]
        assert 0 <= cache["entries"] <= cache["insertions"]
        assert 0 <= cache["evictions"] <= cache["insertions"]
        assert_hit_rate(cache)

    assert 256 in stats["thumbnails"]["cacheable_sizes"]
    assert stats["thumbnails"]["entries"] is None
    assert stats["thumbnails"]["used_bytes"] is None
    assert_hit_rate(stats["thumbnails"])

    for _ in range(2):
        json_response(api_client.get(f"/records/{record['id']}/tags"))
    after = json_response(api_client.get("/stats/cache"))["caches"]["record_exists"]
    before = caches["record_exists"]
    if before["enabled"]:
        assert after["hits"] >= before["hits"] + 1
        assert after["used_bytes"] == after["entries"] * 4
        assert after["allocated_bytes"] >= after["used_bytes"]
    else:
        assert after["misses"] >= before["misses"] + 2


def test_thumbnail_cache_usage(api_client):
    stats = json_response(api_client.get("/stats/cache", params={"include_thumbnail_size": True}))
    assert stats["thumbnails"]["entries"] >= 0
    assert stats["thumbnails"]["used_bytes"] >= 0


def test_cache_stats_html(api_client):
    response = api_client.get("/stats/cache.html")
    assert response.status_code == 200, response.text
    assert response.headers["content-type"].split(";", 1)[0] == "text/html"
    assert "no-store" in response.headers["cache-control"]
    assert "Hit rate" in response.text and "Used / budget" in response.text
    stats = json_response(api_client.get("/stats/cache"))
    expected_names = {
        "mime": "(mime_id) -> (name, best_extension)",
        "record_hashes": "(record_id) -> (sha256)",
        "namespace_names": "(namespace_id) -> (namespace_text)",
        "record_exists": "record_id",
        "record_ids": "(sha256) -> (record_id)",
        "tag_exists": "tag_id",
        "tag_ids": "(tag_key) -> (tag_id)",
        "tag_names": "(tag_id) -> (tag_text)",
        "tag_metadata": "(tag_id) -> (namespace_id, namespace_text, subtag_text)",
        "namespaces": "(input_text) -> (namespace_id, namespace_text)",
        "tag_domains": "(tag_domain_id) -> (domain_name)",
    }
    for key, name in expected_names.items():
        assert stats["caches"][key]["display_name"] == name
    for name in [*expected_names.values(), "thumbnails"]:
        assert f'<th scope="row">{name}</th>' in response.text
    assert response.text.count('aria-label="Usage"') == sum(c["enabled"] for c in stats["caches"].values())


def test_cached_file_identity(api_client, imported_record):
    before = json_response(api_client.get("/stats/cache"))["caches"]
    for _ in range(2):
        response = api_client.get(f"/records/{imported_record['id']}/file")
        assert response.status_code == 200
        assert response.content == imported_record["bytes"]
        assert response.headers["content-type"].split(";", 1)[0] == "image/png"
        assert imported_record["sha256"] in response.headers["etag"]

    after = json_response(api_client.get("/stats/cache"))["caches"]
    for name in ("record_hashes", "mime"):
        counter = "hits" if before[name]["enabled"] else "misses"
        assert after[name][counter] > before[name][counter]


def test_namespace_name_reuse(api_client, record, isolated_tag_domain):
    from uuid import uuid4

    pair = {"namespace": f"cache_{uuid4().hex}", "subtag": "sample"}
    tag_id = json_response(api_client.post("/tags/create", json=[pair]))[0]["tag_id"]
    info = json_response(api_client.get(f"/tags/{tag_id}/info"))
    numeric = {"namespace": info["namespace"]["id"], "subtag": pair["subtag"]}
    before = json_response(api_client.get("/stats/cache"))["caches"]["namespace_names"]
    json_response(api_client.post("/records/tags/add", params={"tag_domain_id": isolated_tag_domain},
                                  json={"records": [record["id"]], "sets": [[numeric]]}))
    after = json_response(api_client.get("/stats/cache"))["caches"]["namespace_names"]
    counter = "hits" if before["enabled"] else "misses"
    assert after[counter] > before[counter]
    groups = json_response(api_client.get(f"/records/{record['id']}/tags"))
    assert any(group["tag_domain_id"] == isolated_tag_domain and tag_id in group["tag_ids"] for group in groups)


@pytest.mark.parametrize("size", [0, 4097])
def test_thumbnail_job_rejects_invalid_size(api_client, size):
    response = api_client.post("/jobs/thumbnails/generate", params={"size": size})
    assert response.status_code == 400, response.text


def test_thumbnail_job_fills_missing_cache_entries(api_client, imported_record):
    import time

    def generate(**params):
        job = json_response(api_client.post("/jobs/thumbnails/generate", params=params))
        deadline = time.monotonic() + 60
        while True:
            status = json_response(api_client.get(f"/jobs/{job['job_id']}/status"))
            if status["completed"]:
                break
            assert time.monotonic() < deadline, status
            time.sleep(0.1)

        assert status["status"] == "completed", status
        counts = status["response"]
        assert counts == status["progress"]
        assert counts["size"] == 256
        assert counts["processed_count"] == sum(
            counts[key] for key in ("generated_count", "cached_count", "skipped_count", "failed_count")
        )
        return counts

    first = generate()
    assert first["generated_count"] >= 1, first

    before = json_response(api_client.get("/stats/cache"))["thumbnails"]
    response = api_client.get(f"/records/{imported_record['id']}/thumbnail", params={"size": 256})
    assert response.status_code == 200, response.text
    assert response.headers["content-type"].split(";", 1)[0] == "image/webp"
    after = json_response(api_client.get("/stats/cache"))["thumbnails"]
    assert after["hits"] > before["hits"]
    assert after["writes"] == before["writes"]

    second = generate(size=256)
    assert second["cached_count"] >= first["cached_count"] + first["generated_count"]
    assert second["generated_count"] == 0, second
