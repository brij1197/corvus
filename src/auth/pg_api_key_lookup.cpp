#include "corvus/auth/pg_api_key_lookup.h"
#include <pqxx/pqxx>

namespace corvus::auth
{
    namespace
    {
        // A lookup stuck behind a lock holds a worker thread. Failing it gives
        // the caller a 503 instead of stalling every other request.
        void limit_query_time(pqxx::transaction_base &txn)
        {
            txn.exec("SET LOCAL statement_timeout = '2s'");
        }
    } // namespace

    ApiKeyLookup make_pg_api_key_lookup(std::shared_ptr<db::PgPool> pool)
    {
        return [pool = std::move(pool)](const std::string &key_hash) -> std::optional<ApiKeyRecord>
        {
            try
            {
                auto conn = pool->acquire();
                pqxx::read_transaction txn(conn.get());
                limit_query_time(txn);
                const auto rows = txn.exec_params(
                    "SELECT k.client_id::text, k.scopes, "
                    "       extract(epoch FROM k.expires_at)::bigint, k.id::text "
                    "FROM api_keys k "
                    "JOIN clients c ON c.id = k.client_id "
                    "WHERE k.key_hash = $1 "
                    "  AND k.is_active "
                    "  AND c.is_active "
                    "  AND (k.expires_at IS NULL OR k.expires_at > now())",
                    key_hash);

                if (rows.empty())
                    return std::nullopt;

                const auto &row = rows[0];
                ApiKeyRecord record;
                record.client_id = row[0].as<std::string>();
                record.scopes = row[1].as<std::string>();
                if (!row[2].is_null())
                    record.expires_at = std::chrono::system_clock::time_point{
                        std::chrono::seconds{row[2].as<long long>()}};
                record.key_id = row[3].as<std::string>();
                return record;
            }
            catch (const std::exception &e)
            {
                throw ApiKeyBackendError(
                    std::string("API key store unavailable: ") + e.what());
            }
        };
    }

    ClientCheck make_pg_client_check(std::shared_ptr<db::PgPool> pool)
    {
        return [pool = std::move(pool)](const std::string &client_id)
        {
            try
            {
                auto conn = pool->acquire();
                pqxx::read_transaction txn(conn.get());
                limit_query_time(txn);
                return !txn.exec_params("SELECT 1 FROM clients WHERE id = $1 AND is_active",
                                        client_id)
                            .empty();
            }
            catch (const std::exception &e)
            {
                throw ClientBackendError(std::string("client store unavailable: ") + e.what());
            }
        };
    }
} // namespace corvus::auth