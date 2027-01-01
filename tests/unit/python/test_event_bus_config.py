"""Static checks on the compose wiring the event bus relies on (ADR-0006)."""

from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[3]
SERVICES = yaml.safe_load((ROOT / "docker-compose.yml").read_text())["services"]


def core_env() -> dict[str, str]:
    return dict(e.split("=", 1) for e in SERVICES["corvus-core"]["environment"])


def test_event_streams_are_never_evicted_or_lost():
    command = SERVICES["redis-events"]["command"]
    assert "--appendonly yes" in command
    assert "--appendfsync always" in command
    assert "--maxmemory-policy noeviction" in command
    assert any(v.endswith(":/data") for v in SERVICES["redis-events"]["volumes"])


def test_core_publishes_to_the_events_redis_not_the_cache():
    host = core_env()["CORVUS_EVENTS_REDIS_HOST"]
    assert host == "redis-events" != core_env()["CORVUS_REDIS_HOST"]
    assert set(SERVICES["corvus-core"]["networks"]) & set(SERVICES[host]["networks"])


def test_core_starts_without_the_events_redis():
    depends = SERVICES["corvus-core"]["depends_on"]["redis-events"]
    assert depends["condition"] == "service_started"


def test_postgres_does_not_lose_committed_changes():
    """A change lost in a crash could already have had its event published."""
    assert "synchronous_commit=off" not in SERVICES["postgres"]["command"]
