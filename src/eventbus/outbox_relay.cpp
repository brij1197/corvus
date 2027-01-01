#include "corvus/eventbus/outbox_relay.h"

#include <map>
#include <pqxx/pqxx>
#include <string>

namespace corvus::eventbus
{

    namespace
    {
        OutgoingEvent row_to_event(const pqxx::row &row)
        {
            OutgoingEvent out;
            out.stream = row["stream"].as<std::string>();
            out.event.sequence = row["sequence"].as<std::int64_t>();
            out.event.id = row["id"].as<std::string>();
            out.event.type = row["type"].as<std::string>();
            out.event.version = row["version"].as<int>();
            out.event.occurred_at = row["occurred_at"].as<std::string>();
            out.event.client_id = row["client_id"].as<std::string>();
            out.event.correlation_id = row["correlation_id"].as<std::string>();
            out.event.actor = row["actor"].as<std::string>();
            out.event.payload = nlohmann::json::parse(row["payload"].as<std::string>());
            return out;
        }
    } // namespace

    OutboxRelay::OutboxRelay(std::shared_ptr<db::PgPool> pool, EventProducer producer,
                             std::size_t batch_size)
        : pool_(std::move(pool)), producer_(std::move(producer)), batch_size_(batch_size)
    {
    }

    std::size_t OutboxRelay::publish_pending()
    {
        std::size_t total = 0;
        for (;;)
        {
            const auto published = publish_batch();
            total += published;
            if (published < batch_size_)
                return total;
        }
    }

    std::size_t OutboxRelay::publish_batch()
    {
        // Before locking any rows, so they aren't held while Redis is down.
        producer_.connect();

        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        txn.exec("SET LOCAL statement_timeout = '5s'");
        const auto rows = txn.exec_params(
            "SELECT sequence, id, stream, type, version, client_id, correlation_id, actor, "
            "       payload::text AS payload, "
            "       to_char(occurred_at AT TIME ZONE 'UTC', "
            "               'YYYY-MM-DD\"T\"HH24:MI:SS.US\"Z\"') AS occurred_at "
            "FROM event_outbox "
            "ORDER BY sequence "
            "LIMIT $1 "
            "FOR UPDATE SKIP LOCKED",
            static_cast<long long>(batch_size_));
        if (rows.empty())
            return 0;

        std::vector<OutgoingEvent> events;
        events.reserve(static_cast<std::size_t>(rows.size()));
        for (const auto &row : rows)
            events.push_back(row_to_event(row));

        const auto results = producer_.publish(events);

        std::string sequences;
        std::map<std::string, std::size_t> per_stream;
        std::size_t published = 0;
        const std::string *first_error = nullptr;
        for (std::size_t i = 0; i < events.size(); ++i)
        {
            if (!results[i].ok())
            {
                if (!first_error)
                    first_error = &results[i].error;
                continue;
            }
            sequences += (sequences.empty() ? "" : ",") + std::to_string(events[i].event.sequence);
            ++per_stream[events[i].stream];
            ++published;
        }

        txn.exec_params("DELETE FROM event_outbox WHERE sequence = ANY($1::bigint[])",
                        "{" + sequences + "}");
        txn.commit();

        if (observer_)
            for (const auto &[stream, count] : per_stream)
                observer_(stream, count);

        if (first_error)
            throw PublishError(std::to_string(events.size() - published) + " of " +
                               std::to_string(events.size()) +
                               " events not published: " + *first_error);
        return published;
    }

} // namespace corvus::eventbus
