import re
import time
import uuid

RESOURCES = "/v1/resources"


def scrape(client) -> str:
    resp = client.get("/metrics")
    assert resp.status_code == 200, resp.text
    return resp.text


def sample(text: str, name: str, **labels) -> float:
    """Value of one series, or 0.0 if it hasn't been recorded yet."""
    for line in text.splitlines():
        if not line.startswith((name + "{", name + " ")):
            continue
        found = dict(re.findall(r'(\w+)="([^"]*)"', line))
        if all(found.get(k) == str(v) for k, v in labels.items()):
            return float(line.rsplit(" ", 1)[1])
    return 0.0


class TestMetricsEndpoint:
    def test_needs_no_credentials(self, client):
        assert client.get("/metrics").status_code == 200

    def test_is_prometheus_text_format(self, client):
        resp = client.get("/metrics")
        assert resp.headers["content-type"].startswith("text/plain; version=0.0.4")
        assert "# TYPE http_requests_total counter" in resp.text
        assert "# TYPE http_request_duration_seconds histogram" in resp.text

    def test_exposes_expected_metric_names(self, client):
        text = scrape(client)
        for name in (
            "http_requests_total",
            "http_request_duration_seconds_bucket",
            "http_request_duration_seconds_sum",
            "http_request_duration_seconds_count",
            "corvus_build_info",
        ):
            assert re.search(rf"^{name}{{", text, re.MULTILINE), f"{name} missing"

    def test_is_not_rate_limited(self, client):
        for _ in range(150):  # the bucket holds 100
            assert client.get("/metrics").status_code == 200


class TestHttpRequestMetrics:
    def test_counts_requests_by_route_method_and_status(self, api, client):
        labels = {"endpoint": "/health", "method": "GET", "status": "200"}
        before = sample(scrape(client), "http_requests_total", **labels)

        for _ in range(3):
            api.get("/health")

        after = sample(scrape(client), "http_requests_total", **labels)
        assert after - before == 3

    def test_endpoint_label_is_the_route_pattern_not_the_url(self, api, client, tenant):
        created = [
            api.post(
                RESOURCES,
                headers=tenant.headers,
                json={"kind": "server", "name": f"m-{i}"},
            ).json()["data"]["id"]
            for i in range(2)
        ]
        for rid in created:
            assert (
                api.get(f"{RESOURCES}/{rid}", headers=tenant.headers).status_code == 200
            )

        text = scrape(client)
        for rid in created:
            assert rid not in text, "a resource id leaked into a metric label"
        assert (
            sample(
                text,
                "http_requests_total",
                endpoint="/v1/resources/{id}",
                method="GET",
                status="200",
            )
            >= 2
        )

    def test_requests_rejected_before_routing_are_counted(self, api, client):
        """A 401 from the auth middleware never reaches a handler but must still show up."""
        labels = {"endpoint": "/v1/resources", "method": "GET", "status": "401"}
        before = sample(scrape(client), "http_requests_total", **labels)

        assert api.get(RESOURCES).status_code == 401

        assert sample(scrape(client), "http_requests_total", **labels) - before == 1

    def test_unknown_urls_share_one_series(self, api, client):
        labels = {"endpoint": "unmatched", "status": "404"}
        before = sample(scrape(client), "http_requests_total", **labels)

        for i in range(3):
            assert api.get(f"/no-such-page-{i}").status_code == 404

        text = scrape(client)
        assert "no-such-page" not in text
        assert sample(text, "http_requests_total", **labels) - before == 3

    def test_duration_histogram_counts_match_request_counts(self, api, client):
        api.get("/health")
        text = scrape(client)
        labels = {"endpoint": "/health", "method": "GET", "status": "200"}
        assert sample(text, "http_request_duration_seconds_count", **labels) == sample(
            text, "http_requests_total", **labels
        )


def wait_for(predicate, timeout=25.0, interval=0.5):
    """Poll until predicate() is truthy; return its last value."""
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value or time.monotonic() > deadline:
            return value
        time.sleep(interval)


class TestResourceMetrics:
    def test_operations_are_timed_by_outcome(self, api, client, tenant):
        name = "corvus_resource_operation_duration_seconds_count"
        before = scrape(client)

        created = api.post(
            RESOURCES, headers=tenant.headers, json={"kind": "server", "name": "op-1"}
        ).json()["data"]
        api.post(
            RESOURCES, headers=tenant.headers, json={"kind": "server", "name": "op-1"}
        )
        api.get(f"{RESOURCES}/{created['id']}", headers=tenant.headers)
        api.get(f"{RESOURCES}/{uuid.uuid4()}", headers=tenant.headers)
        api.delete(f"{RESOURCES}/{created['id']}", headers=tenant.headers)

        after = scrape(client)
        for operation, outcome in [
            ("create", "ok"),
            ("create", "conflict"),
            ("get", "ok"),
            ("get", "not_found"),
            ("delete", "ok"),
        ]:
            delta = sample(after, name, operation=operation, outcome=outcome) - sample(
                before, name, operation=operation, outcome=outcome
            )
            assert delta == 1, f"{operation}/{outcome}: {delta}"

    def test_resource_counts_reach_the_gauge(self, api, client, tenant):
        """Counts are refreshed every 15 s, so allow one interval plus slack."""
        status = f"probe-{uuid.uuid4().hex[:8]}"
        for i in range(3):
            api.post(
                RESOURCES,
                headers=tenant.headers,
                json={"kind": "metrics-probe", "name": f"count-{i}", "status": status},
            )

        def counted():
            return sample(
                scrape(client),
                "corvus_managed_resources",
                kind="metrics-probe",
                status=status,
            )

        assert wait_for(lambda: counted() == 3), (
            f"gauge never reached 3 (last: {counted()})"
        )

    def test_resource_counts_are_fresh(self, client):
        refreshed = wait_for(
            lambda: sample(
                scrape(client), "corvus_managed_resources_refreshed_timestamp_seconds"
            )
        )
        assert time.time() - refreshed < 30


class TestCacheMetrics:
    def test_resource_reads_count_hits_and_misses(self, api, client, tenant):
        created = api.post(
            RESOURCES,
            headers=tenant.headers,
            json={"kind": "server", "name": "cache-1"},
        ).json()["data"]
        url = f"{RESOURCES}/{created['id']}"
        before = scrape(client)

        api.get(url, headers=tenant.headers)  # miss, then cached
        api.get(url, headers=tenant.headers)  # hit
        api.get(url, headers=tenant.headers)  # hit

        after = scrape(client)
        hits = sample(after, "cache_hits_total", prefix="resource") - sample(
            before, "cache_hits_total", prefix="resource"
        )
        misses = sample(after, "cache_misses_total", prefix="resource") - sample(
            before, "cache_misses_total", prefix="resource"
        )
        assert (hits, misses) == (2, 1)

    def test_api_key_lookups_count_hits(self, api, client, reader):
        api.get(RESOURCES, headers=reader.key_headers)  # caches the key
        before = sample(scrape(client), "cache_hits_total", prefix="apikeys")

        for _ in range(3):
            api.get(RESOURCES, headers=reader.key_headers)

        assert (
            sample(scrape(client), "cache_hits_total", prefix="apikeys") - before == 3
        )


class TestCapacityMetrics:
    def test_pool_and_worker_gauges_are_exposed(self, client):
        text = scrape(client)
        assert sample(text, "corvus_db_pool_max_connections") == 10
        assert sample(text, "corvus_executor_threads") == 10
        assert sample(text, "corvus_executor_queue_capacity") == 256
        for state in ("in_use", "idle"):
            assert re.search(
                rf'^corvus_db_pool_connections{{state="{state}"}} ', text, re.MULTILINE
            )
        assert "# TYPE corvus_executor_rejected_total counter" in text
        assert re.search(r"^corvus_executor_queue_depth ", text, re.MULTILINE)
        assert re.search(r"^corvus_executor_busy_threads ", text, re.MULTILINE)

    def test_pool_acquires_are_timed(self, api, client, tenant):
        name = "corvus_db_pool_acquire_duration_seconds_count"
        before = sample(scrape(client), name, outcome="ok")
        api.get(RESOURCES, headers=tenant.headers)  # list always reads Postgres
        assert sample(scrape(client), name, outcome="ok") > before