"""
The observability stack, live: Prometheus scrapes corvus-core and Redis,
every dashboard query runs, and Grafana has provisioned the dashboards with
working datasources.

Needs the full compose stack (docker compose up). Static checks on the same
config live in tests/unit/python/test_observability_config.py.
"""

import json
import os
import re
import time
from pathlib import Path

import httpx
import pytest
from conftest import unavailable

ROOT = Path(__file__).resolve().parents[2]
DASHBOARDS = sorted(
    (ROOT / "observability/grafana/provisioning/dashboards").glob("*.json")
)

PROMETHEUS_URL = os.environ.get("CORVUS_PROMETHEUS_URL", "http://localhost:9090")
GRAFANA_URL = os.environ.get("CORVUS_GRAFANA_URL", "http://localhost:3000")
GRAFANA_AUTH = ("admin", os.environ.get("GRAFANA_PASSWORD", "admin"))

# Prometheus scrapes every 15 s; allow a few rounds after the stack starts.
SCRAPE_TIMEOUT = 60.0


def wait_for(predicate, timeout=SCRAPE_TIMEOUT, interval=1.0):
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value or time.monotonic() > deadline:
            return value
        time.sleep(interval)


def panel_queries(dashboard: dict):
    for panel in dashboard["panels"]:
        for p in [panel, *panel.get("panels", [])]:
            for target in p.get("targets", []):
                if "expr" in target:
                    yield p["title"], target["expr"]


def as_promql(expr: str) -> str:
    """Replace Grafana's macros and variables with values Prometheus accepts."""
    expr = expr.replace("$__rate_interval", "1m").replace("$__interval", "1m")
    return re.sub(r"\$\{?(\w+)\}?", ".*", expr)


@pytest.fixture(scope="module")
def prometheus():
    client = httpx.Client(base_url=PROMETHEUS_URL, timeout=10.0)
    try:
        ready = wait_for(lambda: _ok(client, "/-/ready"), timeout=30)
    except httpx.HTTPError as exc:
        unavailable("Prometheus", str(exc))
    if not ready:
        unavailable("Prometheus", f"{PROMETHEUS_URL}/-/ready never answered 200")
    yield client
    client.close()


@pytest.fixture(scope="module")
def grafana():
    client = httpx.Client(base_url=GRAFANA_URL, auth=GRAFANA_AUTH, timeout=10.0)
    try:
        ready = wait_for(lambda: _ok(client, "/api/health"), timeout=60)
    except httpx.HTTPError as exc:
        unavailable("Grafana", str(exc))
    if not ready:
        unavailable("Grafana", f"{GRAFANA_URL}/api/health never answered 200")
    yield client
    client.close()


def _ok(client: httpx.Client, path: str) -> bool:
    try:
        return client.get(path).status_code == 200
    except httpx.TransportError:
        return False


def instant(prometheus: httpx.Client, query: str) -> list:
    resp = prometheus.get("/api/v1/query", params={"query": query})
    body = resp.json()
    assert resp.status_code == 200 and body["status"] == "success", (query, body)
    return body["data"]["result"]


class TestPrometheus:
    @pytest.mark.parametrize("job", ["corvus-core", "redis"])
    def test_scrape_target_is_up(self, prometheus, job):
        def health():
            targets = prometheus.get("/api/v1/targets").json()["data"]["activeTargets"]
            return [t["health"] for t in targets if t["labels"]["job"] == job]

        assert wait_for(lambda: health() == ["up"]), f"{job}: {health()}"

    @pytest.mark.parametrize(
        "query",
        [
            'up{job="corvus-core"} == 1',
            "http_requests_total",
            "corvus_build_info",
            "corvus_db_pool_max_connections",
            "corvus_executor_threads",
            "corvus_managed_resources_refreshed_timestamp_seconds",
            "redis_memory_used_bytes",
            "redis_up == 1",
        ],
    )
    def test_core_series_are_scraped(self, prometheus, query):
        assert wait_for(lambda: instant(prometheus, query)), f"no series for {query}"

    @pytest.mark.parametrize("path", DASHBOARDS, ids=lambda p: p.stem)
    def test_every_dashboard_query_runs(self, prometheus, path):
        for title, expr in panel_queries(json.loads(path.read_text())):
            resp = prometheus.get("/api/v1/query", params={"query": as_promql(expr)})
            body = resp.json()
            assert body["status"] == "success", f"{path.stem} / {title}: {body}"


class TestGrafana:
    def test_dashboards_are_provisioned(self, grafana):
        expected = {json.loads(p.read_text())["uid"] for p in DASHBOARDS}

        def found():
            hits = grafana.get("/api/search", params={"tag": "corvus"}).json()
            return {h["uid"] for h in hits}

        assert wait_for(lambda: expected <= found(), timeout=30), found()
        for uid in expected:
            resp = grafana.get(f"/api/dashboards/uid/{uid}")
            assert resp.status_code == 200, resp.text
            assert resp.json()["meta"]["provisioned"] is True

    @pytest.mark.parametrize("uid", ["prometheus", "timescaledb"])
    def test_datasource_is_healthy(self, grafana, uid):
        resp = grafana.get(f"/api/datasources/uid/{uid}/health")
        assert resp.status_code == 200, resp.text
        assert resp.json()["status"] == "OK", resp.text
