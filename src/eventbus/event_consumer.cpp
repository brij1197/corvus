#include "corvus/eventbus/event_consumer.h"

#include <utility>

namespace corvus::eventbus
{

    namespace
    {
        std::string text(const redisReply *reply)
        {
            return {reply->str, reply->len};
        }

        Fields read_fields(const redisReply *reply)
        {
            Fields fields;
            for (std::size_t i = 0; i + 1 < reply->elements; i += 2)
                fields.emplace_back(text(reply->element[i]), text(reply->element[i + 1]));
            return fields;
        }
    } // namespace

    EventConsumer::EventConsumer(ConsumerConfig config, Handler handler)
        : config_(std::move(config)), handler_(std::move(handler))
    {
        // Redis stays silent while it waits for an event, so the connection
        // must be more patient than that.
        config_.redis.command_timeout_ms += static_cast<int>(config_.wait.count());
    }

    void EventConsumer::connect()
    {
        if (redis_ && redis_->is_connected())
            return;

        redis_.emplace(config_.redis);
        try
        {
            // "0" starts a new group at the oldest event in the stream.
            redis_->execute({"XGROUP", "CREATE", config_.stream, config_.group, "0", "MKSTREAM"});
        }
        catch (const db::RedisCommandError &e)
        {
            const bool already_exists = std::string(e.what()).starts_with("BUSYGROUP");
            if (!already_exists)
                throw;
        }
    }

    PollResult EventConsumer::poll()
    {
        try
        {
            connect();

            // ">" asks for events no worker in this group has received yet.
            const auto reply = redis_->execute(
                {"XREADGROUP", "GROUP", config_.group, config_.name,
                 "COUNT", std::to_string(config_.batch_size),
                 "BLOCK", std::to_string(config_.wait.count()),
                 "STREAMS", config_.stream, ">"});

            PollResult result;
            if (reply.is_nil())
                return result;

            // The reply is [[stream, [[entry id, [field, value, ...]], ...]]].
            const auto *entries = reply->element[0]->element[1];
            for (std::size_t i = 0; i < entries->elements; ++i)
            {
                const auto entry_id = text(entries->element[i]->element[0]);
                try
                {
                    handler_(from_fields(read_fields(entries->element[i]->element[1])));
                }
                catch (const std::exception &e)
                {
                    result.failed.push_back({entry_id, e.what()});
                    continue;
                }
                redis_->execute({"XACK", config_.stream, config_.group, entry_id});
                ++result.processed;
            }
            return result;
        }
        catch (...)
        {
            // Start the next poll with a new connection. That also recreates
            // the group if it was deleted.
            redis_.reset();
            throw;
        }
    }

} // namespace corvus::eventbus
