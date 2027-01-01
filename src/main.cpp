#include <drogon/drogon.h>
#include "corvus/gateway/router.h"
#include "corvus/gateway/metrics_middleware.h"
#include "corvus/eventbus/event_producer.h"
#include "corvus/eventbus/outbox.h"
#include "corvus/eventbus/outbox_relay.h"
#include "corvus/metrics/periodic_task.h"
#include "corvus/gateway/blocking_executor.h"
#include "corvus/gateway/health_probe.h"
#include "corvus/gateway/rate_limiter.h"
#include "corvus/gateway/request_size_limit.h"
#include "corvus/gateway/request_id_middleware.h"
#include "corvus/auth/middleware.h"
#include "corvus/auth/jwt_validator.h"
#include "corvus/auth/api_key_validator.h"
#include "corvus/auth/pg_api_key_lookup.h"
#include "corvus/db/pg_pool.h"
#include "corvus/db/redis_connection.h"
#include "corvus/db/cache_aside.h"
#include "corvus/db/migration_runner.h"
#include "corvus/resources/resource_repository.h"
#include "corvus/resources/resource_service.h"
#include "corvus/resources/resource_routes.h"
#include "corvus/version.h"
#include "corvus/api/response.h"
#include "corvus/api/request_id.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    constexpr int kListenPort = 8080;
    constexpr std::size_t kDbPoolSize = 10;
    // Blocking work mostly waits on a Postgres connection, so more workers
    // than connections would only queue on the pool instead of here.
    constexpr std::size_t kWorkerThreads = kDbPoolSize;
    // Beyond this many waiting requests, shed load with 503 rather than let
    // latency grow without bound.
    constexpr std::size_t kMaxQueuedRequests = 256;
    // corvus_managed_resources is a full-table GROUP BY, so it is refreshed on
    // this schedule rather than per scrape. Matches the 15 s scrape interval.
    constexpr std::chrono::seconds kResourceCountInterval{15};
    constexpr std::chrono::seconds kOutboxBacklogInterval{15};
    constexpr std::chrono::milliseconds kEventRelayInterval{250};

    corvus::metrics::Sample sample(double value, prometheus::Labels labels = {})
    {
        return {std::move(labels), value};
    }

    std::string env_or(const char *var, const char *fallback)
    {
        const char *v = std::getenv(var);
        return (v && *v) ? v : fallback;
    }

    bool env_flag(const char *var, bool fallback)
    {
        const char *v = std::getenv(var);
        if (!v || !*v)
            return fallback;
        const std::string value{v};
        return value == "1" || value == "true" || value == "TRUE";
    }

} // namespace

int main(int argc, char *argv[])
{
    if (argc > 1 && std::strcmp(argv[1], "--health-check") == 0)
    {
        const auto result = corvus::gateway::probe_http_health(
            "127.0.0.1", kListenPort);
        (result.healthy ? std::cout : std::cerr)
            << (result.healthy ? "ok: " : "unhealthy: ") << result.detail << "\n";
        return result.healthy ? 0 : 1;
    }

    // Created first: the pool, caches and validators report into it.
    auto metrics = std::make_shared<corvus::metrics::Metrics>(
        std::string{corvus::version::string()});

    std::shared_ptr<corvus::auth::JwtValidator> jwt_validator;
    try
    {
        jwt_validator = std::make_shared<corvus::auth::JwtValidator>();
    }
    catch (const corvus::auth::JwtConfigError &e)
    {
        std::cerr << "FATAL: " << e.what() << "\n";
        return 1;
    }

    std::shared_ptr<corvus::auth::ApiKeyValidator> api_key_validator;
    try
    {
        api_key_validator = std::make_shared<corvus::auth::ApiKeyValidator>();
    }
    catch (const corvus::auth::ApiKeyConfigError &e)
    {
        std::cerr << "FATAL: " << e.what() << "\n";
        return 1;
    }

    std::shared_ptr<corvus::db::PgPool> pg_pool;
    try
    {
        corvus::db::PoolConfig pool_config;
        pool_config.connection_string =
            corvus::db::connection_string_from_env();
        pool_config.min_connections = 2;
        pool_config.max_connections = kDbPoolSize;
        pool_config.on_acquire = [metrics](std::chrono::nanoseconds waited, std::string_view outcome)
        {
            metrics->observe_db_acquire(std::chrono::duration<double>(waited).count(), outcome);
        };

        pg_pool = std::make_shared<corvus::db::PgPool>(pool_config);
        LOG_INFO << "PostgreSQL pool ready (" << pg_pool->size()
                 << " connections)";
    }
    catch (const std::exception &e)
    {
        std::cerr << "FATAL: PostgreSQL unavailable: " << e.what() << "\n";
        return 1;
    }

    api_key_validator->set_lookup(corvus::auth::make_pg_api_key_lookup(pg_pool));
    api_key_validator->set_cache_observer(
        [metrics](corvus::db::CacheLookup result)
        {
            switch (result)
            {
            case corvus::db::CacheLookup::hit:
                metrics->record_cache_hit("apikeys");
                break;
            case corvus::db::CacheLookup::miss:
                metrics->record_cache_miss("apikeys");
                break;
            case corvus::db::CacheLookup::error:
                metrics->record_cache_error("apikeys");
                break;
            }
        });

    if (env_flag("CORVUS_RUN_MIGRATIONS", true))
    {
        try
        {
            const auto migrations_dir =
                env_or("CORVUS_MIGRATIONS_DIR",
                       "/usr/local/share/corvus/migrations");

            corvus::db::MigrationRunner runner(pg_pool, migrations_dir);
            const int applied = runner.migrate();

            if (applied > 0)
                LOG_INFO << "Applied " << applied << " migration(s), schema at "
                         << "version " << runner.current_version();
            else
                LOG_INFO << "Schema up to date at version "
                         << runner.current_version();
        }
        catch (const std::exception &e)
        {
            std::cerr << "FATAL: migrations failed: " << e.what() << "\n";
            return 1;
        }
    }
    else
    {
        LOG_INFO << "Skipping migrations (CORVUS_RUN_MIGRATIONS=false)";
    }

    std::shared_ptr<corvus::db::RedisConnection> redis;
    std::shared_ptr<corvus::db::CacheAside> cache;
    try
    {
        redis = std::make_shared<corvus::db::RedisConnection>(
            corvus::db::redis_config_from_env());
        corvus::db::CacheConfig cache_config;
        cache_config.on_lookup = [metrics](std::string_view prefix, corvus::db::CacheLookup result)
        {
            switch (result)
            {
            case corvus::db::CacheLookup::hit:
                metrics->record_cache_hit(prefix);
                break;
            case corvus::db::CacheLookup::miss:
                metrics->record_cache_miss(prefix);
                break;
            case corvus::db::CacheLookup::error:
                metrics->record_cache_error(prefix);
                break;
            }
        };
        cache = std::make_shared<corvus::db::CacheAside>(*redis, cache_config);
        LOG_INFO << "Redis cache ready";
    }
    catch (const std::exception &e)
    {
        std::cerr << "FATAL: Redis unavailable: " << e.what() << "\n";
        return 1;
    }

    auto resource_repository =
        std::make_shared<corvus::resources::ResourceRepository>(pg_pool);
    auto resource_service =
        std::make_shared<corvus::resources::ResourceService>(
            resource_repository, cache);

    resource_service->set_operation_observer(
        [metrics](std::string_view operation, std::string_view outcome, double seconds)
        { metrics->observe_resource_operation(operation, outcome, seconds); });

    auto executor = std::make_shared<corvus::gateway::BlockingExecutor>(
        kWorkerThreads, kMaxQueuedRequests);

    metrics->add_sampled_gauge(
        "corvus_db_pool_connections", "Postgres connections, by state.",
        [pool = std::weak_ptr(pg_pool)]
        {
            const auto p = pool.lock();
            if (!p)
                return std::vector<corvus::metrics::Sample>{};
            const auto in_use = static_cast<double>(p->in_use());
            const auto total = static_cast<double>(p->size());
            return std::vector{sample(in_use, {{"state", "in_use"}}),
                               sample(total - in_use, {{"state", "idle"}})};
        });
    metrics->add_sampled_gauge(
        "corvus_db_pool_max_connections", "Most Postgres connections the pool will open.",
        [] { return std::vector{sample(static_cast<double>(kDbPoolSize))}; });
    metrics->add_sampled_gauge(
        "corvus_executor_threads", "Worker threads for blocking work.",
        [ex = std::weak_ptr(executor)]
        {
            const auto e = ex.lock();
            return e ? std::vector{sample(static_cast<double>(e->threads()))}
                     : std::vector<corvus::metrics::Sample>{};
        });
    metrics->add_sampled_gauge(
        "corvus_executor_busy_threads", "Worker threads running a task right now.",
        [ex = std::weak_ptr(executor)]
        {
            const auto e = ex.lock();
            return e ? std::vector{sample(static_cast<double>(e->busy()))}
                     : std::vector<corvus::metrics::Sample>{};
        });
    metrics->add_sampled_gauge(
        "corvus_executor_queue_depth", "Requests waiting for a worker thread.",
        [ex = std::weak_ptr(executor)]
        {
            const auto e = ex.lock();
            return e ? std::vector{sample(static_cast<double>(e->queued()))}
                     : std::vector<corvus::metrics::Sample>{};
        });
    metrics->add_sampled_gauge(
        "corvus_executor_queue_capacity", "Most requests that may wait; beyond it they get 503.",
        [ex = std::weak_ptr(executor)]
        {
            const auto e = ex.lock();
            return e ? std::vector{sample(static_cast<double>(e->max_queued()))}
                     : std::vector<corvus::metrics::Sample>{};
        });
    metrics->add_sampled_counter(
        "corvus_executor_rejected_total", "Requests shed with 503 because the queue was full.",
        [ex = std::weak_ptr(executor)]
        {
            const auto e = ex.lock();
            return e ? std::vector{sample(static_cast<double>(e->rejected()))}
                     : std::vector<corvus::metrics::Sample>{};
        });

    corvus::metrics::PeriodicTask resource_counts(
        kResourceCountInterval,
        [resource_repository, metrics]
        {
            std::vector<corvus::metrics::ResourceCount> counts;
            for (auto &row : resource_repository->count_by_kind_status())
                counts.push_back({std::move(row.kind), std::move(row.status),
                                  static_cast<double>(row.count)});
            const auto now = std::chrono::duration<double>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            metrics->set_resource_counts(std::move(counts), now);
        },
        [](const std::exception &e)
        { LOG_WARN << "refreshing corvus_managed_resources failed: " << e.what(); });

    std::shared_ptr<corvus::eventbus::OutboxRelay> event_relay;
    try
    {
        // A connection of its own, so the relay never competes with requests.
        corvus::db::PoolConfig relay_pool;
        relay_pool.connection_string = corvus::db::connection_string_from_env();
        relay_pool.min_connections = 1;
        relay_pool.max_connections = 1;
        event_relay = std::make_shared<corvus::eventbus::OutboxRelay>(
            std::make_shared<corvus::db::PgPool>(relay_pool),
            corvus::eventbus::EventProducer(corvus::eventbus::events_redis_config_from_env()));
    }
    catch (const std::exception &e)
    {
        std::cerr << "FATAL: event relay: " << e.what() << "\n";
        return 1;
    }
    event_relay->set_observer(
        [metrics](std::string_view stream, std::size_t events)
        { metrics->record_events_published(stream, events); });

    // Logs when publishing starts and stops failing, not on every attempt.
    auto relay_failing = std::make_shared<bool>(false);
    corvus::metrics::PeriodicTask event_relay_task(
        kEventRelayInterval,
        [event_relay, relay_failing]
        {
            event_relay->publish_pending();
            if (std::exchange(*relay_failing, false))
                LOG_INFO << "publishing events works again";
        },
        [relay_failing](const std::exception &e)
        {
            if (!std::exchange(*relay_failing, true))
                LOG_ERROR << "publishing events failed; they wait in the outbox: " << e.what();
        });

    corvus::metrics::PeriodicTask outbox_backlog_task(
        kOutboxBacklogInterval,
        [pg_pool, metrics]
        {
            const auto backlog = corvus::eventbus::read_backlog(*pg_pool);
            metrics->set_outbox_backlog(static_cast<double>(backlog.pending),
                                        backlog.oldest_age_seconds);
        },
        [](const std::exception &e)
        { LOG_WARN << "refreshing the event outbox metrics failed: " << e.what(); });

    corvus::gateway::register_request_id_middleware();
    corvus::gateway::register_http_metrics(metrics);
    corvus::gateway::register_request_size_limit_middleware();

    auto rate_limiter = std::make_shared<corvus::gateway::RateLimiter>();
    corvus::gateway::register_rate_limit_middleware(rate_limiter);

    // Register auth middleware (runs before route handlers)
    corvus::auth::register_auth_middleware(jwt_validator, api_key_validator,
                                           corvus::auth::make_pg_client_check(pg_pool), executor);

    LOG_INFO << "Corvus " << corvus::version::string() << " starting";

    // Register routes
    corvus::gateway::register_routes();
    corvus::gateway::register_metrics_route(metrics);
    corvus::gateway::register_readiness_route(
        pg_pool, corvus::db::redis_config_from_env(), executor);
    corvus::resources::register_resource_routes(resource_service, executor);

    corvus::gateway::register_catchall_routes();

    // Configure and run Drogon
    drogon::app()
        .setLogPath("")
        .setLogLevel(trantor::Logger::kInfo)
        .addListener("0.0.0.0", kListenPort)
        .setThreadNum(4)
        .setClientMaxBodySize(10 * 1024 * 1024)
        .setClientMaxMemoryBodySize(10 * 1024 * 1024)
        .setCustomErrorHandler(
            [](drogon::HttpStatusCode code,
               const drogon::HttpRequestPtr &req) -> drogon::HttpResponsePtr
            {
                const auto request_id = corvus::api::get_request_id(req);

                drogon::HttpResponsePtr resp;

                if (code == drogon::k404NotFound)
                {
                    resp = corvus::api::respond_error(
                        corvus::api::ErrorCode::not_found,
                        "The requested resource does not exist.",
                        request_id);
                }
                else if (code == drogon::k405MethodNotAllowed)
                {
                    resp = corvus::api::respond_error(
                        corvus::api::ErrorCode::bad_request,
                        "Method not allowed.",
                        request_id);
                }
                else
                {
                    resp = corvus::api::respond_error(
                        corvus::api::ErrorCode::internal_error,
                        "An unexpected error occurred.",
                        request_id);
                }

                resp->addHeader("X-Request-ID", request_id);
                return resp;
            })
        .run();

    return 0;
}