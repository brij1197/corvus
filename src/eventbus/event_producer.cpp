#include "corvus/eventbus/event_producer.h"

#include <cstdlib>

namespace corvus::eventbus
{

    void EventProducer::connect()
    {
        if (!redis_ || !redis_->is_connected())
            redis_.emplace(config_);
        // A frozen Redis still accepts data and runs it on waking, so each retry
        // would publish the batch again.
        if (!redis_->ping())
            throw db::RedisCommandError("events Redis is not answering");
    }

    std::vector<PublishResult> EventProducer::publish(const std::vector<OutgoingEvent> &events)
    {
        connect();

        std::vector<std::vector<std::string>> commands;
        commands.reserve(events.size());
        for (const auto &[stream, event] : events)
        {
            std::vector<std::string> command{"XADD", stream, "*"};
            for (auto &[name, value] : to_fields(event))
            {
                command.push_back(std::move(name));
                command.push_back(std::move(value));
            }
            commands.push_back(std::move(command));
        }

        std::vector<PublishResult> results;
        results.reserve(events.size());
        for (auto &reply : redis_->pipeline(commands))
        {
            PublishResult result;
            (reply.ok ? result.entry_id : result.error) = std::move(reply.text);
            results.push_back(std::move(result));
        }
        return results;
    }

    db::RedisConfig events_redis_config_from_env()
    {
        const auto env = [](const char *name) -> std::string
        {
            const char *value = std::getenv(name);
            return value ? value : "";
        };
        const auto number = [&](const char *name, int fallback)
        {
            const auto value = env(name);
            try
            {
                return value.empty() ? fallback : std::stoi(value);
            }
            catch (const std::exception &)
            {
                throw db::RedisConfigError(std::string(name) + " must be a number");
            }
        };

        db::RedisConfig config;
        config.host = env("CORVUS_EVENTS_REDIS_HOST");
        if (config.host.empty())
            throw db::RedisConfigError(
                "CORVUS_EVENTS_REDIS_HOST is not set. Events need their own Redis "
                "with persistence on and eviction off (ADR-0006).");
        config.port = number("CORVUS_EVENTS_REDIS_PORT", 6379);
        config.password = env("CORVUS_EVENTS_REDIS_PASSWORD");
        config.db = number("CORVUS_EVENTS_REDIS_DB", 0);
        return config;
    }

} // namespace corvus::eventbus
