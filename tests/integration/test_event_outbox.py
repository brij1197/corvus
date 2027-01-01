"""
Resource changes made through the API reach the Redis event stream.

Each test has its own tenant, so it finds its events by client_id.
"""

import json
import time

import pytest

RESOURCES = "/v1/resources"
STREAM = "corvus:events:resources"


def events_for(events_redis, client_id: str) -> list[dict]:
    entries = [fields for _, fields in events_redis.xrange(STREAM)]
    mine = [e for e in entries if e["client_id"] == client_id]
    return [{**e, "payload": json.loads(e["payload"])} for e in mine]


def wait_for_events(events_redis, client_id: str, count: int) -> list[dict]:
    deadline = time.monotonic() + 10
    while True:
        events = events_for(events_redis, client_id)
        if len(events) >= count or time.monotonic() > deadline:
            assert len(events) == count, [e["type"] for e in events]
            return events
        time.sleep(0.1)


def create(api, headers, name="evt-1", **extra) -> dict:
    resp = api.post(
        RESOURCES, headers={**headers, **extra}, json={"kind": "server", "name": name}
    )
    assert resp.status_code == 201, resp.text
    return resp.json()["data"]


def test_each_change_publishes_its_event(api, events_redis, tenant):
    created = create(api, tenant.headers)
    url = f"{RESOURCES}/{created['id']}"
    updated = api.patch(url, headers=tenant.headers, json={"status": "active"})
    assert updated.status_code == 200
    assert api.delete(url, headers=tenant.headers).status_code == 200

    events = wait_for_events(events_redis, tenant.client_id, 3)
    assert [e["type"] for e in events] == [
        "resource.created",
        "resource.updated",
        "resource.deleted",
    ]
    assert events[0]["payload"] == created
    assert events[1]["payload"] == {**updated.json()["data"], "changed": ["status"]}
    assert events[2]["payload"] == {
        "id": created["id"],
        "kind": "server",
        "name": "evt-1",
    }

    sequences = [int(e["sequence"]) for e in events]
    assert sequences == sorted(set(sequences))
    assert len({e["id"] for e in events}) == 3
    assert {e["version"] for e in events} == {"1"}


def test_event_carries_the_request_id(api, events_redis, tenant):
    create(api, tenant.headers, **{"X-Request-ID": "itest-request-1"})
    [event] = wait_for_events(events_redis, tenant.client_id, 1)
    assert event["correlation_id"] == "itest-request-1"


def test_unsafe_request_id_is_replaced(api, events_redis, tenant):
    create(api, tenant.headers, **{"X-Request-ID": b"\xff\xfe"})
    [event] = wait_for_events(events_redis, tenant.client_id, 1)
    assert len(event["correlation_id"]) == 36


def test_actor_is_the_key_or_the_token_subject(api, events_redis, pg_cursor, tenant):
    create(api, tenant.key_headers, name="by-key")
    create(api, tenant.key_headers, name="by-cached-key")
    create(api, tenant.jwt_headers, name="by-token")

    pg_cursor.execute(
        "SELECT id FROM api_keys WHERE client_id = %s", (tenant.client_id,)
    )
    key_actor = f"apikey:{pg_cursor.fetchone()[0]}"
    events = wait_for_events(events_redis, tenant.client_id, 3)
    assert [e["actor"] for e in events] == [key_actor, key_actor, "jwt:itest-a"]
    assert tenant.api_key not in json.dumps(events)


def test_rejected_changes_publish_nothing(api, events_redis, tenant):
    created = create(api, tenant.headers)
    duplicate = {"kind": "server", "name": "evt-1"}
    assert (
        api.post(RESOURCES, headers=tenant.headers, json=duplicate).status_code == 409
    )
    missing = f"{RESOURCES}/00000000-0000-4000-8000-000000000000"
    assert api.delete(missing, headers=tenant.headers).status_code == 404
    assert (
        api.patch(missing, headers=tenant.headers, json={"status": "x"}).status_code
        == 404
    )

    # Published last, so nothing from the rejected calls can still be on its way.
    api.delete(f"{RESOURCES}/{created['id']}", headers=tenant.headers)
    events = wait_for_events(events_redis, tenant.client_id, 2)
    assert [e["type"] for e in events] == ["resource.created", "resource.deleted"]


def test_published_events_leave_the_outbox(api, events_redis, pg_cursor, tenant):
    create(api, tenant.headers)
    wait_for_events(events_redis, tenant.client_id, 1)

    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        pg_cursor.execute(
            "SELECT count(*) FROM event_outbox WHERE client_id = %s",
            (tenant.client_id,),
        )
        if pg_cursor.fetchone()[0] == 0:
            return
        time.sleep(0.1)
    pytest.fail("the event was published but is still in the outbox")


def test_event_metrics_are_exposed(api, client, events_redis, tenant):
    create(api, tenant.headers)
    wait_for_events(events_redis, tenant.client_id, 1)
    text = client.get("/metrics").text
    assert f'corvus_events_published_total{{stream="{STREAM}"}}' in text
    assert "corvus_event_outbox_pending " in text
    assert "corvus_event_outbox_oldest_age_seconds " in text


def test_events_redis_is_durable(events_redis):
    config = events_redis.config_get("*")
    assert config["appendonly"] == "yes"
    assert config["appendfsync"] == "always"
    assert config["maxmemory-policy"] == "noeviction"
