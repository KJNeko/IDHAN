import time

from api_test_helpers import json_response


def test_vacuum_analyze_job(api_client):
    job = json_response(api_client.post("/jobs/database/vacuum"))
    deadline = time.monotonic() + 90
    while True:
        status = json_response(api_client.get(f"/jobs/{job['job_id']}/status"))
        if status["completed"]:
            break
        assert time.monotonic() < deadline, status
        time.sleep(0.1)

    assert status["status"] == "completed", status
    result = status["response"]
    assert result == status["progress"]
    assert result["kind"] == "database_vacuum"
    assert result["total_count"] == result["completed_count"] > 0
    assert result["failed_count"] == 0
