"""URL classification with the bundled downloader enabled. No URLs are queued or fetched."""

import pytest


@pytest.mark.parametrize("url", [
    "https://example.invalid/photo.jpg",
    "https://x.com/example/status/123",
    "https://e621.net/posts?md5=0123456789abcdef0123456789abcdef",
    "ftp://e621.net/posts/123",
])
def test_unsupported_url_is_unknown_to_companion(api_client, url):
    response = api_client.get("/hyapi/add_urls/get_url_info", params={"url": url})
    assert response.status_code == 200, response.text
    info = response.json()
    assert info["url_type"] == 5
    assert info["url_type_string"] == info["match_name"] == "unknown url"
    assert info["can_parse"] is False
    assert info["cannot_parse_reason"] == "unknown url class"


@pytest.mark.parametrize("url, url_type, label, can_parse", [
    ("https://e621.net/posts/123", 0, "post url", True),
    ("https://e621.net/posts?tags=wolf", 3, "gallery url", True),
    ("https://cdn.discordapp.com/attachments/123/456/image.png", 2, "file url", False),
])
def test_supported_hydrus_url(api_client, url, url_type, label, can_parse):
    response = api_client.get("/hyapi/add_urls/get_url_info", params={"url": url})
    assert response.status_code == 200, response.text
    info = response.json()
    assert info["url_type"] == url_type
    assert info["url_type_string"] == label
    assert info["can_parse"] is can_parse
    assert ("cannot_parse_reason" in info) == (not can_parse)
