# Alerts

Prometheus evaluates the rules in `observability/prometheus/rules/corvus.yml`
every 15 seconds. Firing and pending alerts show at
<http://localhost:9090/alerts> and in the **Alerts** row of the
**Corvus / API gateway** dashboard. Nothing sends notifications yet: that needs
Alertmanager.

| Alert | Severity | Fires when |
|---|---|---|
| [CorvusDown](#corvusdown) | critical | corvus-core can't be scraped for 2 min |
| [HighErrorRate](#higherrorrate) | critical | Over 5% of requests return 5xx for 5 min |
| [HighLatency](#highlatency) | warning | p95 latency is over 1 s for 10 min |
| [RequestsShed](#requestsshed) | warning | The worker pool rejected requests in the last 5 min |
| [DBConnectionPoolNearFull](#dbconnectionpoolnearfull) | warning | Over 90% of pooled connections in use for 5 min |
| [DBConnectionPoolTimeouts](#dbconnectionpooltimeouts) | critical | A request timed out waiting for a connection in the last 5 min |
| [LowCacheHitRate](#lowcachehitrate) | warning | A cache prefix's hit rate is under 50% for 15 min |
| [ResourceCountsStale](#resourcecountsstale) | warning | Resource counts haven't refreshed for over 2 min |
| [RedisDown](#redisdown) | critical | redis_exporter can't reach Redis for 1 min |
| [RedisEvictingKeys](#redisevictingkeys) | warning | Redis evicts over 1 key/s for 10 min |
| [ScrapeTargetDown](#scrapetargetdown) | warning | Any other scrape target is down for 5 min |

Ratio alerts (HighErrorRate, HighLatency, LowCacheHitRate) also need a minimum
amount of traffic, so one failed request out of two doesn't page anyone.

## Changing or adding an alert

1. Edit `observability/prometheus/rules/corvus.yml`. Keep annotations static
   (no `{{ $value }}`); `{{ $labels.x }}` is fine.
2. Add cases to `tests/prometheus/corvus_rules_test.yml`: at least one where
   the alert fires and one where it stays quiet.
3. Add a section to this page named exactly after the alert.
4. Run the checks:

   ```bash
   pytest tests/unit/python
   docker run --rm -v "$PWD:/repo:ro" -w /repo --entrypoint promtool \
     prom/prometheus:v3.16.0 test rules tests/prometheus/corvus_rules_test.yml
   ```

---

## CorvusDown

**Means:** Prometheus has had no answer from `corvus-core:8080/metrics` for 2 minutes. The API is probably down too.

**Check:**
- `docker compose ps corvus-core`: is it running, restarting or unhealthy?
- `docker compose logs --tail 100 corvus-core`: a crash, or a startup failure such as a migration error or a missing `CORVUS_JWT_PUBLIC_KEY`?
- `curl -s localhost:8080/health`: up but not scrapeable points at Prometheus networking instead.

## HighErrorRate

**Means:** Over 5% of requests have returned a 5xx for 5 minutes.

**Check:**
- API gateway dashboard, **Server error ratio by endpoint**: one endpoint or all of them?
- All endpoints at once usually means a dependency: look for **RedisDown**, **DBConnectionPoolTimeouts** or Postgres errors in `docker compose logs corvus-core`.
- 503s with **RequestsShed** firing mean overload, not a bug.

## HighLatency

**Means:** The slowest 5% of requests have taken over a second for 10 minutes.

**Check:**
- API gateway dashboard, **p95 latency by endpoint**: which endpoints?
- Data layer dashboard: rising **Waiting for a connection** means pool contention; a falling **Hit ratio** means more reads reach Postgres.
- Worker pool **Queue depth** near capacity means requests wait for a worker before any work starts.

## RequestsShed

**Means:** The blocking-work queue was full and requests got 503 (ADR-0005).

**Check:**
- API gateway dashboard, worker pool row: busy threads at the thread count and queue depth at capacity confirm overload.
- Find what made work slow: database waits (**DBConnectionPoolNearFull**) or a burst of traffic (**Requests / s**).
- Raising the worker or queue size only helps if the database can take the extra load.

## DBConnectionPoolNearFull

**Means:** Over 90% of the Postgres pool has been handed out for 5 minutes. New requests are close to waiting.

**Check:**
- Data layer dashboard: **Connections** and **Waiting for a connection**.
- Long-running queries hold connections: `SELECT pid, now() - query_start AS age, query FROM pg_stat_activity WHERE state <> 'idle' ORDER BY age DESC;`
- Postgres allows 20 connections in total, so the pool can't simply grow past that.

## DBConnectionPoolTimeouts

**Means:** At least one request waited the full acquire timeout without getting a connection and returned 503.

**Check:**
- Same as **DBConnectionPoolNearFull**; this is the stage after it.
- Data layer dashboard, **Acquires / s by outcome**: steady timeouts or one burst?

## LowCacheHitRate

**Means:** For one cache prefix, fewer than half of lookups have been answered from Redis for 15 minutes. The alert's `prefix` label says which.

**Check:**
- Data layer dashboard, **Hit ratio by prefix** and **Lookups / s**.
- **RedisEvictingKeys** firing means the cache is too small for the working set.
- A burst of new keys (new tenants, first reads after a deploy) lowers the rate for a while and recovers on its own.
- `resource` lookups only hit after the first read of each resource, so traffic spread across many resources hits less.

## ResourceCountsStale

**Means:** The background poller behind `corvus_managed_resources` hasn't succeeded for over 2 minutes. It normally runs every 15 seconds.

**Check:**
- `docker compose logs corvus-core | grep corvus_managed_resources`: the poller logs each failure as "refreshing corvus_managed_resources failed".
- The count query has a 5 s statement timeout; a slow or overloaded Postgres makes it fail.

## RedisDown

**Means:** redis_exporter can't reach Redis. Caches and API key lookups fall back to Postgres, so the database takes more load.

**Check:**
- `docker compose ps redis` and `docker compose logs --tail 50 redis`.
- Watch Postgres pool alerts: they often follow.

## RedisEvictingKeys

**Means:** Redis has evicted over one key per second for 10 minutes to stay under `maxmemory`. Redis runs `allkeys-lru`, so being at the limit is normal; sustained evictions mean the working set doesn't fit.

**Check:**
- Data layer dashboard, **Redis memory** and **Hit ratio by prefix**.
- Raise `--maxmemory` in `docker-compose.yml`, or shorten cache TTLs.

## ScrapeTargetDown

**Means:** Prometheus hasn't scraped a target other than corvus-core for 5 minutes. Its metrics stop, and alerts that depend on them (such as **RedisDown**) can't fire.

**Check:**
- <http://localhost:9090/targets>: the error column says why.
- `docker compose ps` for the service named in the alert's `job` label.
