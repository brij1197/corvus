#pragma once
#include "corvus/db/pg_pool.h"
#include "corvus/eventbus/event.h"
#include <pqxx/pqxx>
#include <string_view>

namespace corvus::eventbus
{

    // Stores an event in the caller's transaction, so it is published if and
    // only if that transaction commits. Call it after changing the row the
    // event describes: that row's lock is what keeps `sequence` in order.
    void enqueue(pqxx::transaction_base &txn, std::string_view stream, const NewEvent &event);

    struct OutboxBacklog
    {
        long long pending{0};
        double oldest_age_seconds{0};
    };

    OutboxBacklog read_backlog(db::PgPool &pool);

} // namespace corvus::eventbus
