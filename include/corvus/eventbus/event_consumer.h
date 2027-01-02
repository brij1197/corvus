#pragma once
#include "corvus/db/redis_connection.h"
#include "corvus/eventbus/event.h"
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace corvus::eventbus
{

    struct ConsumerConfig
    {
        db::RedisConfig redis;
        std::string stream;
        std::string group; // the job, e.g. "audit"; every group sees every event
        std::string name;  // this worker; must be unique within the group
        std::size_t batch_size{50};
        std::chrono::milliseconds wait{5000}; // how long poll() waits for an event; 0 would wait forever
    };

    struct FailedEvent
    {
        std::string entry_id;
        std::string error;
    };

    struct PollResult
    {
        std::size_t processed{0};
        std::vector<FailedEvent> failed;
    };

    // Reads events from a Redis stream as one member of a consumer group.
    // Not thread-safe.
    class EventConsumer
    {
    public:
        // Called once per delivery. Throwing means the event wasn't processed.
        // The same event can arrive twice, so handling a repeat must be safe.
        using Handler = std::function<void(const Event &)>;

        // Doesn't connect yet, so a worker can start while Redis is down.
        EventConsumer(ConsumerConfig config, Handler handler);

        // Waits for new events and handles one batch. A failed event stays
        // pending in the group and doesn't stop the events after it.
        // Throws if Redis fails; the next call reconnects.
        PollResult poll();

    private:
        void connect();

        ConsumerConfig config_;
        Handler handler_;
        std::optional<db::RedisConnection> redis_;
    };

} // namespace corvus::eventbus
