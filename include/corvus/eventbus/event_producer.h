#pragma once
#include "corvus/db/redis_connection.h"
#include "corvus/eventbus/event.h"
#include <optional>
#include <string>
#include <vector>

namespace corvus::eventbus
{

    struct OutgoingEvent
    {
        std::string stream;
        Event event;
    };

    struct PublishResult
    {
        std::string entry_id; // empty if the event wasn't stored
        std::string error;

        bool ok() const noexcept { return !entry_id.empty(); }
    };

    // Appends events to Redis streams. Not thread-safe.
    class EventProducer
    {
    public:
        // Doesn't connect yet, so the server can start while Redis is down.
        explicit EventProducer(db::RedisConfig config) : config_(std::move(config)) {}

        // Connects if needed and checks that Redis answers. Throws
        // db::RedisConfigError or db::RedisCommandError.
        void connect();

        // One result per event, in order. An event reported as failed may still
        // have been stored if the connection dropped before Redis replied.
        std::vector<PublishResult> publish(const std::vector<OutgoingEvent> &events);

    private:
        db::RedisConfig config_;
        std::optional<db::RedisConnection> redis_;
    };

    // Reads CORVUS_EVENTS_REDIS_HOST, _PORT, _PASSWORD and _DB. The host is
    // required: falling back to the cache Redis would lose events silently.
    db::RedisConfig events_redis_config_from_env();

} // namespace corvus::eventbus
