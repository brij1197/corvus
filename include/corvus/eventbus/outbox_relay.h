#pragma once
#include "corvus/db/pg_pool.h"
#include "corvus/eventbus/event_producer.h"
#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace corvus::eventbus
{

    struct PublishError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // Moves events from the outbox to Redis. Several relays can share one
    // outbox. A crash between publishing and deleting publishes events twice.
    class OutboxRelay
    {
    public:
        using PublishObserver = std::function<void(std::string_view stream, std::size_t events)>;

        OutboxRelay(std::shared_ptr<db::PgPool> pool, EventProducer producer,
                    std::size_t batch_size = 100);

        // Publishes until the outbox is empty and returns how many events went
        // out. Throws if any couldn't be published; those stay in the outbox.
        std::size_t publish_pending();

        void set_observer(PublishObserver observer) { observer_ = std::move(observer); }

    private:
        std::size_t publish_batch();

        std::shared_ptr<db::PgPool> pool_;
        EventProducer producer_;
        std::size_t batch_size_;
        PublishObserver observer_;
    };

} // namespace corvus::eventbus
