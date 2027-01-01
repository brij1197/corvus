#include "corvus/eventbus/outbox.h"

namespace corvus::eventbus
{

    void enqueue(pqxx::transaction_base &txn, std::string_view stream, const NewEvent &event)
    {
        txn.exec_params(
            "INSERT INTO event_outbox "
            "  (stream, type, version, client_id, correlation_id, actor, payload) "
            "VALUES ($1, $2, $3, $4, $5, $6, $7::jsonb)",
            std::string(stream), event.type, event.version, event.client_id,
            event.correlation_id, event.actor, event.payload.dump());
    }

    OutboxBacklog read_backlog(db::PgPool &pool)
    {
        auto conn = pool.acquire();
        pqxx::read_transaction txn(conn.get());
        txn.exec("SET LOCAL statement_timeout = '5s'");
        const auto row = txn.exec(
            "SELECT count(*), "
            "       coalesce(extract(epoch FROM now() - min(occurred_at)), 0)::float8 "
            "FROM event_outbox")[0];
        return {row[0].as<long long>(), row[1].as<double>()};
    }

} // namespace corvus::eventbus
