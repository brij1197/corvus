"""
Static checks on the observability config: Grafana dashboards and
datasources, Prometheus scrape config and alert rules, and the compose wiring
behind them. promtool runs the alert rules themselves in CI
(tests/prometheus/corvus_rules_test.yml).

No running stack needed. tests/integration/test_observability_stack.py runs
the same dashboards against a live Prometheus and Grafana.
"""

import json
import re
from pathlib import Path

import promql_parser
import pytest
import yaml

ROOT = Path(__file__).resolve().parents[3]
GRAFANA = ROOT / "observability/grafana/provisioning"
DASHBOARDS = sorted((GRAFANA / "dashboards").glob("*.json"))

# Labels each metric carries. Update alongside src/metrics/metrics.cpp and the
# samplers in src/main.cpp: a dashboard that groups or filters by a label the
# metric doesn't have shows nothing, without any error.
CORVUS_LABELS = {
    "http_requests_total": {"endpoint", "method", "status"},
    "http_request_duration_seconds": {"endpoint", "method", "status"},
    "corvus_resource_operation_duration_seconds": {"operation", "outcome"},
    "cache_hits_total": {"prefix"},
    "cache_misses_total": {"prefix"},
    "cache_errors_total": {"prefix"},
    "corvus_db_pool_acquire_duration_seconds": {"outcome"},
    "corvus_managed_resources": {"kind", "status"},
    "corvus_managed_resources_refreshed_timestamp_seconds": set(),
    "corvus_event_outbox_pending": set(),
    "corvus_event_outbox_oldest_age_seconds": set(),
    "corvus_events_published_total": {"stream"},
    "corvus_build_info": {"version"},
    "corvus_db_pool_connections": {"state"},
    "corvus_db_pool_max_connections": set(),
    "corvus_executor_threads": set(),
    "corvus_executor_busy_threads": set(),
    "corvus_executor_queue_depth": set(),
    "corvus_executor_queue_capacity": set(),
    "corvus_executor_rejected_total": set(),
}

# From redis_exporter (oliver006/redis_exporter, pinned in docker-compose.yml).
REDIS_EXPORTER_METRICS = {
    "redis_up",
    "redis_memory_used_bytes",
    "redis_memory_max_bytes",
    "redis_evicted_keys_total",
    "redis_commands_processed_total",
}

# Prometheus adds these to every scraped series.
TARGET_LABELS = {"job", "instance"}

# Series Prometheus generates itself, with the labels queries may use.
# ALERTS carries each alert's own labels too (severity, component, ...).
BUILTIN_SERIES = {
    "up": set(),
    "ALERTS": {"alertname", "alertstate", "severity", "component", "prefix"},
}

RULES = ROOT / "observability/prometheus/rules/corvus.yml"
RULE_TESTS = ROOT / "tests/prometheus/corvus_rules_test.yml"
ALERTS_DOC = ROOT / "docs/operations/alerts.md"


def code_metrics() -> dict[str, str]:
    """Every metric the server registers, mapped to its type."""
    found = {}
    metrics_cpp = (ROOT / "src/metrics/metrics.cpp").read_text()
    for kind, name in re.findall(
        r'Build(Counter|Gauge|Histogram)\(\)\s*\.Name\("([^"]+)"\)', metrics_cpp
    ):
        found[name] = kind.lower()
    main_cpp = (ROOT / "src/main.cpp").read_text()
    for kind, name in re.findall(
        r'add_sampled_(gauge|counter)\(\s*"([^"]+)"', main_cpp
    ):
        found[name] = kind
    return found


def load(path: Path):
    return yaml.safe_load(path.read_text())


def panels(dashboard: dict):
    for panel in dashboard["panels"]:
        yield panel
        yield from panel.get("panels", [])


def queries(dashboard: dict):
    """(panel title, PromQL) for every Prometheus target in the dashboard."""
    for panel in panels(dashboard):
        for target in panel.get("targets", []):
            if "expr" in target:
                yield panel["title"], target["expr"]


def as_promql(expr: str) -> str:
    """Replace Grafana's macros and variables with values Prometheus accepts."""
    expr = expr.replace("$__rate_interval", "1m").replace("$__interval", "1m")
    return re.sub(r"\$\{?(\w+)\}?", ".*", expr)


def selectors(node):
    """Yield (metric name, label names used) for each selector in a PromQL AST,
    with the labels it is grouped by attached to the selectors beneath."""

    def walk(n, grouping):
        if isinstance(n, promql_parser.VectorSelector):
            labels = {m.name for m in n.matchers.matchers} - {"__name__"}
            yield n.name, labels | grouping
        elif isinstance(n, promql_parser.MatrixSelector):
            yield from walk(n.vector_selector, grouping)
        elif isinstance(n, promql_parser.AggregateExpr):
            by = set()
            if (
                n.modifier is not None
                and n.modifier.type == promql_parser.AggModifierType.By
            ):
                by = set(n.modifier.labels)
            yield from walk(n.expr, by - {"le"})
        elif isinstance(n, promql_parser.Call):
            for arg in n.args:
                yield from walk(arg, grouping)
        elif isinstance(n, promql_parser.BinaryExpr):
            yield from walk(n.lhs, grouping)
            yield from walk(n.rhs, grouping)
        elif isinstance(
            n,
            (
                promql_parser.ParenExpr,
                promql_parser.UnaryExpr,
                promql_parser.SubqueryExpr,
            ),
        ):
            yield from walk(n.expr, grouping)

    yield from walk(node, set())


def base_name(name: str, types: dict[str, str]) -> str | None:
    """The registered metric a series name belongs to, if any."""
    if name in types:
        return name
    for suffix in ("_bucket", "_sum", "_count"):
        if name.endswith(suffix):
            base = name[: -len(suffix)]
            if types.get(base) == "histogram":
                return base
    return None


# ── Dashboards ─────────────────────────────────────────────────────────────


def test_dashboards_exist():
    assert {p.stem for p in DASHBOARDS} >= {
        "api-gateway",
        "resource-manager",
        "data-layer",
    }


def test_dashboard_uids_are_unique_and_stable():
    uids = [json.loads(p.read_text())["uid"] for p in DASHBOARDS]
    assert len(uids) == len(set(uids))
    for uid in uids:
        assert re.fullmatch(r"[a-z0-9-]{1,40}", uid), uid


def test_label_map_covers_every_registered_metric():
    assert set(code_metrics()) == set(CORVUS_LABELS)


@pytest.mark.parametrize("path", DASHBOARDS, ids=lambda p: p.stem)
class TestDashboard:
    def test_is_valid_and_not_editable(self, path):
        dashboard = json.loads(path.read_text())
        assert dashboard["title"].startswith("Corvus / ")
        assert dashboard["editable"] is False  # provisioned: edit the JSON
        assert "corvus" in dashboard["tags"]

    def test_panel_ids_are_unique(self, path):
        ids = [p["id"] for p in panels(json.loads(path.read_text()))]
        assert len(ids) == len(set(ids))

    def test_panels_fit_the_grid(self, path):
        for panel in panels(json.loads(path.read_text())):
            pos = panel["gridPos"]
            assert pos["x"] + pos["w"] <= 24, panel["title"]

    def test_uses_only_provisioned_datasources(self, path):
        provisioned = {
            d["uid"]
            for d in load(GRAFANA / "datasources/datasources.yaml")["datasources"]
        }
        dashboard = json.loads(path.read_text())
        refs = [p["datasource"] for p in panels(dashboard) if "datasource" in p]
        refs += [
            t["datasource"] for p in panels(dashboard) for t in p.get("targets", [])
        ]
        refs += [
            v["datasource"]
            for v in dashboard["templating"]["list"]
            if "datasource" in v
        ]
        for ref in refs:
            assert ref["uid"] in provisioned, ref

    def test_every_query_parses(self, path):
        for title, expr in queries(json.loads(path.read_text())):
            try:
                promql_parser.parse(as_promql(expr))
            except ValueError as exc:
                pytest.fail(f"{path.stem} / {title}: {exc}\n  {expr}")

    def test_queries_name_real_metrics_and_labels(self, path):
        for title, expr in queries(json.loads(path.read_text())):
            check_names(f"{path.stem} / {title}", expr)


def check_names(where: str, expr: str):
    """Every series a query reads exists, with every label it filters or groups by."""
    types = code_metrics()
    for name, labels in selectors(promql_parser.parse(as_promql(expr))):
        at = f"{where}: {name}"
        if name in BUILTIN_SERIES:
            unknown = labels - BUILTIN_SERIES[name] - TARGET_LABELS
            assert not unknown, f"{at} has no label(s) {sorted(unknown)}"
            continue
        if name in REDIS_EXPORTER_METRICS:
            continue
        assert not name.startswith(
            "redis_"
        ), f"{at} is not a known redis_exporter metric"
        base = base_name(name, types)
        assert base is not None, f"{at} is not registered in src/"
        unknown = labels - CORVUS_LABELS[base] - TARGET_LABELS
        assert not unknown, f"{at} has no label(s) {sorted(unknown)}"


# ── Alert rules ────────────────────────────────────────────────────────────


def alert_rules() -> list[dict]:
    return [rule for group in load(RULES)["groups"] for rule in group["rules"]]


def test_prometheus_loads_the_rules_file():
    config = load(ROOT / "observability/prometheus/prometheus.yml")
    rules_dir = ROOT / "observability/prometheus"
    loaded = {p for pattern in config["rule_files"] for p in rules_dir.glob(pattern)}
    assert RULES in loaded
    mounts = compose()["services"]["prometheus"]["volumes"]
    assert "./observability/prometheus/rules:/etc/prometheus/rules:ro" in mounts


def test_alert_names_are_unique():
    names = [r["alert"] for r in alert_rules()]
    assert len(names) == len(set(names))


@pytest.mark.parametrize("rule", alert_rules(), ids=lambda r: r["alert"])
class TestAlertRule:
    def test_query_parses_and_names_real_metrics(self, rule):
        try:
            promql_parser.parse(rule["expr"])
        except ValueError as exc:
            pytest.fail(f"{rule['alert']}: {exc}")
        check_names(rule["alert"], rule["expr"])

    def test_has_severity_component_and_text(self, rule):
        assert rule["labels"]["severity"] in {"critical", "warning"}
        assert rule["labels"]["component"]
        assert rule["annotations"]["summary"] and rule["annotations"]["description"]

    def test_annotations_are_static(self, rule):
        """Values change every evaluation; static text keeps the promtool
        tests exact and the dashboards show the numbers."""
        for text in rule["annotations"].values():
            assert "$value" not in text, rule["alert"]

    def test_runbook_section_exists(self, rule):
        url = rule["annotations"]["runbook_url"]
        assert url.endswith(f"docs/operations/alerts.md#{rule['alert'].lower()}")
        headings = re.findall(r"^## (\w+)$", ALERTS_DOC.read_text(), re.MULTILINE)
        assert (
            rule["alert"] in headings
        ), f"docs/operations/alerts.md has no '## {rule['alert']}'"

    def test_promtool_tests_make_it_fire(self, rule):
        """Each alert has at least one promtool case expecting it to fire."""
        cases = [
            case
            for group in load(RULE_TESTS)["tests"]
            for case in group.get("alert_rule_test", [])
            if case["alertname"] == rule["alert"]
        ]
        assert any(
            case["exp_alerts"] for case in cases
        ), f"no case in {RULE_TESTS.name} expects {rule['alert']} to fire"
        assert any(
            not case["exp_alerts"] for case in cases
        ), f"no case in {RULE_TESTS.name} checks {rule['alert']} stays quiet"


# ── Datasources and wiring ─────────────────────────────────────────────────


def compose() -> dict:
    return load(ROOT / "docker-compose.yml")


def networks(service: str) -> set[str]:
    return set(compose()["services"][service].get("networks", []))


def test_datasources_have_fixed_uids():
    for ds in load(GRAFANA / "datasources/datasources.yaml")["datasources"]:
        assert ds.get("uid"), f"{ds['name']} needs a fixed uid for the dashboards"


@pytest.mark.parametrize("name", ["Prometheus", "Loki", "Jaeger", "TimescaleDB"])
def test_grafana_can_reach_each_datasource(name):
    """The datasource's host is a compose service sharing a network with Grafana."""
    ds = next(
        d
        for d in load(GRAFANA / "datasources/datasources.yaml")["datasources"]
        if d["name"] == name
    )
    host = re.sub(r"^\w+://", "", ds["url"]).split(":")[0]
    assert (
        host in compose()["services"]
    ), f"{name} points at {host!r}, not a compose service"
    assert networks("grafana") & networks(
        host
    ), f"grafana shares no network with {host}"


def timescaledb_datasource() -> dict:
    return next(
        d
        for d in load(GRAFANA / "datasources/datasources.yaml")["datasources"]
        if d["name"] == "TimescaleDB"
    )


def env_names(service: str) -> set[str]:
    env = compose()["services"][service].get("environment", [])
    if isinstance(env, dict):
        return set(env)
    return {e.split("=", 1)[0] for e in env}


def test_timescaledb_datasource_matches_postgres_service():
    ds = timescaledb_datasource()
    env = compose()["services"]["postgres"]["environment"]
    assert ds["jsonData"]["database"] == env["POSTGRES_DB"]


def test_grafana_reads_postgres_as_the_read_only_role():
    """Grafana runs any SQL a user types in Explore, so it must never log in
    as the database owner (a superuser in the compose stack)."""
    ds = timescaledb_datasource()
    owner = compose()["services"]["postgres"]["environment"]["POSTGRES_USER"]
    assert ds["user"] == "grafana_reader" != owner

    migration = (ROOT / "db/migrations/0004_grafana_reader_role.sql").read_text()
    assert "GRANT SELECT ON audit_log TO grafana_reader" in migration
    assert "default_transaction_read_only = on" in migration

    variable = re.fullmatch(r"\$\{?(\w+)\}?", ds["secureJsonData"]["password"])
    assert variable, "keep the password out of the file; read it from the environment"
    name = variable.group(1)
    assert name in env_names("grafana"), f"grafana's environment doesn't set {name}"
    assert name in env_names(
        "grafana-db-user"
    ), "grafana-db-user must set the same password"
    assert "POSTGRES_PASSWORD" not in env_names(
        "grafana"
    ), "grafana must not be given the database owner's password"


def test_grafana_waits_for_its_database_login():
    depends = compose()["services"]["grafana"]["depends_on"]
    assert depends["grafana-db-user"]["condition"] == "service_completed_successfully"


@pytest.mark.parametrize("service", ["grafana", "prometheus", "loki", "jaeger"])
def test_unauthenticated_uis_listen_on_loopback_only(service):
    for port in compose()["services"][service].get("ports", []):
        assert str(port).startswith(
            "127.0.0.1:"
        ), f"{service} publishes {port} on every interface; bind it to 127.0.0.1"


def test_prometheus_can_reach_every_scrape_target():
    config = load(ROOT / "observability/prometheus/prometheus.yml")
    for job in config["scrape_configs"]:
        for static in job["static_configs"]:
            for target in static["targets"]:
                host = target.split(":")[0]
                assert (
                    host in compose()["services"]
                ), f"{job['job_name']}: {host} isn't a compose service"
                assert networks("prometheus") & networks(
                    host
                ), f"prometheus shares no network with {host}"


def test_redis_exporter_is_pinned_and_can_reach_redis():
    exporter = compose()["services"]["redis-exporter"]
    assert not exporter["image"].endswith(":latest") and ":" in exporter["image"]
    assert networks("redis-exporter") & networks("redis")
