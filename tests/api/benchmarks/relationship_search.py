"""Full-response search acceptance checks for a local PTR clone with IDHAN running."""

import argparse
import math
import os
from statistics import median
from time import perf_counter_ns

import httpx

from local_network import local_api_url


def run(client, name, payload, rounds):
    times = []
    server = []
    response = client.post("/search", json=payload).raise_for_status().json()
    expected = response["record_ids"]
    assert len(expected) == len(set(expected)) > 0, name
    assert not response["truncated"]
    for _ in range(rounds):
        start = perf_counter_ns()
        reply = client.post("/search", json=payload)
        times.append((perf_counter_ns() - start) / 1e6)
        data = reply.raise_for_status().json()
        assert data["record_ids"] == expected, name
        assert data["count"] == len(expected) and not data["truncated"]
        server.append(data["query_ms"])
    p95 = sorted(times)[math.ceil(rounds * .95) - 1]
    print(f"{name:24} {len(expected):8} IDs   query median {median(server):7.1f} ms  "
          f"HTTP median {median(times):7.1f} ms  p95 {p95:7.1f} ms", flush=True)
    return p95


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True, type=local_api_url)
    parser.add_argument("--ptr", type=int, default=13)
    parser.add_argument("--other", type=int, default=7)
    parser.add_argument("--rounds", type=int, default=30)
    parser.add_argument("--case", action="append", help="Run only the named case (repeatable)")
    args = parser.parse_args()
    terms = ["white hair", "blue dress", "blue eyes", "long hair", "outdoors"]
    ptr = {"tag_domains": [args.ptr]}
    cases = {
        "display-popular": {**ptr, "tags": ["rating:explicit"]},
        "storage-popular": {**ptr, "tag_ids": [3033], "display": "storage"},
        "display-rare": {**ptr, "tag_ids": [448114]},
        "storage-rare": {**ptr, "tag_ids": [165269], "display": "storage"},
        "selected-domains": {"tag_domains": [args.ptr, args.other], "tags": ["long hair"]},
        "all-domains": {"tags": ["long hair"]},
        "display-all-popular": {"tags": ["rating:explicit"]},
        "storage-all": {"tag_ids": [3033], "display": "storage"},
        **{f"display-{n}": {**ptr, "tags": terms[:n]} for n in range(1, 6)},
        "storage-2": {**ptr, "tags": terms[:2], "display": "storage"},
    }
    headers = {"X-API-Key": os.environ["IDHAN_TEST_API_KEY"]} if "IDHAN_TEST_API_KEY" in os.environ else {}
    with httpx.Client(base_url=args.url, headers=headers, timeout=10, trust_env=False) as client:
        timings = [run(client, name, cases[name], args.rounds) for name in args.case or cases]
    if max(timings) >= 500:
        raise SystemExit("Search p95 exceeded the 500 ms budget")


if __name__ == "__main__":
    main()
