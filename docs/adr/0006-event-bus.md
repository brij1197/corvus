# ADR-0006: Event bus on Redis Streams, fed by a transactional outbox

**Date:** 2026-12-22

## Context

Epic 6 adds an event bus so work that doesn't belong in the request path runs
asynchronously: writing the audit log, and later notifications, policy checks
and quota accounting. Resource create, update and delete must each emit an
event that one or more consumers process.

Three facts about the current system shape the design:

- **Postgres is the source of truth.** A resource change commits in one
  `pqxx::work` transaction inside `ResourceRepository`. Redis can't join that
  transaction.
- **The existing Redis is a disposable cache.** It runs with `--save ""`,
  `--appendonly no` and `--maxmemory-policy allkeys-lru`. A stream stored there
  is lost on every restart, and can be evicted under memory pressure like any
  cache key.
- **Request workers are sized for requests.** ADR-0005 gives the API 10 worker
  threads matched to 10 pooled Postgres connections, and Postgres allows 20
  connections in total.

## Decision

### 1. Events are written to an outbox in the same transaction as the change

`ResourceRepository` inserts a row into a new `event_outbox` table inside the
same transaction that creates, updates or deletes the resource. Either both
commit or neither does.

A relay in `corvus-core` moves outbox rows to Redis:

1. `BEGIN`, then `SELECT ... FROM event_outbox ORDER BY sequence LIMIT 100 FOR UPDATE SKIP LOCKED`.
2. `XADD` each row to its stream (pipelined).
3. `DELETE` the published rows, then `COMMIT`.

If Redis is down, `XADD` fails, the transaction rolls back and the rows wait.
If the process dies after `XADD` but before `COMMIT`, those events are
published again on the next pass. `SKIP LOCKED` lets several API replicas run
the relay without publishing the same row at the same time.

If Redis rejects only some of a batch, the relay deletes the rows it accepted and
keeps the rest.

Postgres must run with `synchronous_commit` on. With it off, a crash could undo a
change whose event was already published.

The relay polls every 250 ms while idle and loops immediately while a full
batch keeps coming back. Postgres `LISTEN/NOTIFY` could remove the polling
delay later without changing the contract.

### 2. Streams live in a separate, durable Redis

A new `redis-events` compose service runs with `--appendonly yes`,
`--appendfsync always` and `--maxmemory-policy noeviction`. The cache Redis
keeps its settings. When `redis-events` is full, `XADD` returns an error and
the rows stay in the outbox.

The relay deletes an outbox row once `XADD` succeeds, so that reply has to mean
"on disk". `appendfsync everysec` would lose up to a second of events for good
if Redis crashed. `always` costs one fsync per pipelined batch, which is cheap
at this volume.

### 3. Envelope

Every event is one stream entry with flat fields:

| Field            | Example                       | Notes                                                              |
| ---------------- | ----------------------------- | ------------------------------------------------------------------ |
| `id`             | `0193f2c4-...`                | UUID of the outbox row. Consumers deduplicate on it.               |
| `sequence`       | `48213`                       | Outbox insert order. Orders events about the same resource.        |
| `type`           | `resource.updated`            | `<domain>.<past-tense verb>`                                       |
| `version`        | `1`                           | Schema version of `payload` for this `type`                        |
| `occurred_at`    | `2026-12-21T09:30:12.345678Z` | When the transaction making the change started (UTC, microseconds) |
| `client_id`      | `7c1e...`                     | Tenant the change belongs to                                       |
| `correlation_id` | `req-6f2a...`                 | `X-Request-Id` of the request that caused it                       |
| `actor`          | `apikey:3f9c...`              | Credential that made the change. Empty when unknown.               |
| `payload`        | `{"id": ..., "kind": ...}`    | JSON, shape fixed by `type` and `version`                          |

Payloads for version 1:

- `resource.created` and `resource.updated`: the resource as the API returns
  it. `resource.updated` adds `changed`, the list of fields the request set.
- `resource.deleted`: `id`, `kind` and `name` of the deleted resource.

`actor` is `jwt:<subject>` when the request carried a token that names a subject,
otherwise `apikey:<key id>`. The raw key never leaves the auth layer.

The envelope carries no HTTP details (method, path, status code). An event
describes a change to a resource, whatever caused it.

`corvus::eventbus::Event` and `to_fields()` / `from_fields()` implement this
table. The payloads are built in `corvus/resources/resource_events.h`.

Adding a field to a payload is compatible and keeps the version. Removing or
renaming one bumps `version`; producers then emit the new version, and
consumers must handle every version that may still be unprocessed. A consumer
that meets a type it doesn't handle acknowledges it and moves on.

### 4. Topics

| Stream                        | Contents                           |
| ----------------------------- | ---------------------------------- |
| `corvus:events:resources`     | All resource events, all tenants   |
| `corvus:events:resources:dlq` | Events a consumer group gave up on |

One stream per domain, not per tenant. A consumer group reads one stream
instead of discovering and polling one per tenant, and `client_id` is in every
entry for filtering.

**Trimming.** Once a minute the worker runs `XTRIM ... MINID` up to the oldest
entry some group still needs: its oldest pending entry, or its last delivered
one if nothing is pending. Entries nobody has processed are never removed, so a
stuck group makes the stream grow until `redis-events` is full. Events then
wait in the outbox.

A fixed `MAXLEN` was rejected for two reasons. It drops entries whether or not
they were consumed. It also only trims as part of `XADD`, which Redis refuses
when memory is full, so a stream that fills up before reaching the cap stays
stuck even after every entry is processed. `XTRIM` still works in that state.

The dead-letter stream is not trimmed. An operator has to review it.

### 5. Consumers

Consumers run in a new `corvus-worker` process: a second binary built from the
same libraries and shipped in the same image. It has its own small Postgres
pool, so slow event handling can't take connections or threads from API
requests, and it scales separately from the API.

Each kind of side effect is a **consumer group** named after its purpose
(`audit`, later `notifications`). Within a group, entries are shared across
worker replicas; every group sees every event. A new group starts at the oldest
entry in the stream, so changes made before its worker existed are processed too.

Processing loop per group:

1. `XREADGROUP GROUP <group> <consumer> COUNT 50 BLOCK 5000 STREAMS <stream> >`.
2. Run the handler. On success, `XACK`.
3. On failure, leave the entry pending. Every 15 s the worker checks
   `XPENDING` for entries idle over 30 s, claims them with `XCLAIM`, and
   retries. That idle time is the backoff.
4. An entry delivered 5 times goes to `corvus:events:resources:dlq` with the
   original fields plus `error`, `group`, `deliveries` and `entry_id`, and is
   then acknowledged so it stops being retried.

Retries handle failures specific to one event. When a handler fails because
Postgres is unreachable, every event would fail, and five retries would send
them all to the dead-letter stream within minutes. The worker instead stops
reading and claiming, and backs off until Postgres answers. Delivery counts
don't move in the meantime.

**The first consumer is the audit log** (group `audit`, CORV-76). It inserts
one `audit_log` row per event with `ON CONFLICT (id, occurred_at) DO NOTHING`,
using the event's `id` and `occurred_at`, so redelivery changes nothing.
`audit_log` currently requires `method`, `path` and `status_code`, which events
don't carry; a migration makes those three columns nullable. Requests that
change nothing, such as policy denials, emit no event. CORV-78 covers auditing
those in Epic 8.

### 6. Delivery guarantees

- **At-least-once delivery.** Duplicates happen after relay or consumer
  restarts. Handlers must be idempotent, keyed on the event `id`.
- **No ordering on delivery.** Transactions can commit in a different order
  from the one they started in, several relays can interleave, and a group's
  entries are processed in parallel.
- **`sequence` orders events about one resource.** The outbox insert happens
  while the transaction holds the resource's row lock, so a later change always
  gets a higher sequence. A handler that cares about the latest state remembers
  the highest sequence it applied per resource and ignores lower ones.
  `updated_at` can't replace it, because it is the transaction's start time. Of
  two overlapping updates, the one that commits last can carry the older
  timestamp.
- **Delivery delay.** Normally under a second from commit to consumption. The
  alerts in section 7 cover longer delays.

### 7. Observability

New metrics, replacing the names drafted in CORV-59 to match the existing
`corvus_` conventions:

| Metric                                     | Type      | Labels                                  |
| ------------------------------------------ | --------- | --------------------------------------- |
| `corvus_event_outbox_pending`              | gauge     |                                         |
| `corvus_event_outbox_oldest_age_seconds`   | gauge     |                                         |
| `corvus_events_published_total`            | counter   | `stream`                                |
| `corvus_event_consumer_lag`                | gauge     | `stream`, `group` (from `XINFO GROUPS`) |
| `corvus_event_consumer_pending`            | gauge     | `stream`, `group`                       |
| `corvus_events_processed_total`            | counter   | `group`, `type`, `outcome`              |
| `corvus_event_processing_duration_seconds` | histogram | `group`                                 |
| `corvus_events_dead_lettered_total`        | counter   | `group`                                 |

The EventBusLag alert deferred from CORV-53 fires when the oldest outbox row
is over 60 s old, or a group's lag stays over 1 000 for 5 minutes. A second
alert, EventsDeadLettered, fires on any new dead-lettered event.

## Alternatives considered

- **Publish to Redis after the commit, no outbox.** Simpler, but a crash or a
  Redis outage between commit and `XADD` loses the event for good. For an
  audit log that's not acceptable.
- **Postgres as the queue (`SKIP LOCKED` consumers, no Redis).** One fewer
  service and fully transactional. But every consumer polls Postgres, where
  Corvus is already short of connections, and fan-out to several groups has to
  be built by hand. Redis Streams provide consumer groups,
  pending tracking and claiming.
- **Kafka or NATS JetStream.** Suited to larger scale, but heavier to run than one
  more Redis service in a project that already uses Redis.
- **Streams in the cache Redis.** No new service, but no persistence and LRU
  eviction make it unsafe, as above. Switching that Redis to `volatile-lru`
  plus AOF would trade cache performance for durability it doesn't otherwise
  need.
- **Consumers inside `corvus-core`.** Fewer containers, but event handling
  would compete with requests for the 10 pooled connections from ADR-0005.

## Consequences

- One new table (`event_outbox`), one new Redis service, one new process.
- Postgres connections: API pool 10, relay 1, worker 3, Grafana 2. That is 16
  of the 20 allowed, so running a second API replica
  needs a higher `max_connections` first.
- Every resource write does one more `INSERT` in its transaction.
- If Redis is down, events queue in Postgres and the outbox alert fires.
- Replaying the dead-letter stream is manual at first (`XRANGE` and `XADD`
  back). A `corvus-ctl events replay` command fits the CLI epic.
