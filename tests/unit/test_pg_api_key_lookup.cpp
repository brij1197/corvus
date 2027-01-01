#include <gtest/gtest.h>
#include "corvus/auth/pg_api_key_lookup.h"
#include "corvus/db/pg_pool.h"
#include <pqxx/pqxx>
#include <chrono>
#include <random>

using namespace corvus;

class PgApiKeyLookupTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        try
        {
            db::PoolConfig cfg;
            cfg.connection_string = db::connection_string_from_env();
            cfg.min_connections = 1;
            cfg.max_connections = 2;
            pool_ = std::make_shared<db::PgPool>(cfg);
        }
        catch (const std::exception &)
        {
            GTEST_SKIP() << "Postgres not reachable - skipping API key lookup tests.";
        }

        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        const auto rows = txn.exec_params(
            "INSERT INTO clients (name) VALUES ($1) RETURNING id::text",
            "lookup-test-" + std::to_string(std::random_device{}()));
        client_id_ = rows[0][0].as<std::string>();
        txn.commit();
        lookup_ = auth::make_pg_api_key_lookup(pool_);
    }

    void TearDown() override
    {
        if (!pool_ || client_id_.empty())
            return;
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        txn.exec_params("DELETE FROM clients WHERE id = $1", client_id_);
        txn.commit();
    }

    std::string insert_key(const std::string &scopes, bool active, const std::string &expires)
    {
        const std::string hash = auth::ApiKeyValidator::hash_key(
            "lookup-key-" + std::to_string(std::random_device{}()));
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        txn.exec_params(
            "INSERT INTO api_keys (client_id, key_hash, scopes, is_active, expires_at) "
            "VALUES ($1, $2, $3, $4, " +
                expires + ")",
            client_id_, hash, scopes, active);
        txn.commit();
        return hash;
    }

    void disable_client()
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        txn.exec_params("UPDATE clients SET is_active = false WHERE id = $1", client_id_);
        txn.commit();
    }

    std::shared_ptr<db::PgPool> pool_;
    std::string client_id_;
    auth::ApiKeyLookup lookup_;
};

TEST_F(PgApiKeyLookupTest, FindsActiveKey)
{
    const auto rec = lookup_(insert_key("read,write", true, "NULL"));
    ASSERT_TRUE(rec);
    EXPECT_EQ(rec->client_id, client_id_);
    EXPECT_EQ(rec->scopes, "read,write");
    EXPECT_FALSE(rec->expires_at);
}

TEST_F(PgApiKeyLookupTest, ReturnsTheKeysId)
{
    const auto hash = insert_key("read", true, "NULL");
    std::string id;
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        id = txn.exec_params("SELECT id FROM api_keys WHERE key_hash = $1", hash)[0][0].as<std::string>();
    }
    EXPECT_EQ(lookup_(hash)->key_id, id);
}

TEST_F(PgApiKeyLookupTest, UnknownKeyIsNotFound)
{
    EXPECT_FALSE(lookup_(auth::ApiKeyValidator::hash_key("never-issued")));
}

TEST_F(PgApiKeyLookupTest, InactiveKeyIsNotFound)
{
    EXPECT_FALSE(lookup_(insert_key("read", false, "NULL")));
}

TEST_F(PgApiKeyLookupTest, KeyOfDisabledClientIsNotFound)
{
    const auto hash = insert_key("read", true, "NULL");
    ASSERT_TRUE(lookup_(hash));
    disable_client();
    EXPECT_FALSE(lookup_(hash));
}

TEST_F(PgApiKeyLookupTest, ClientCheckAcceptsOnlyActiveClients)
{
    const auto is_active = auth::make_pg_client_check(pool_);
    EXPECT_TRUE(is_active(client_id_));
    EXPECT_FALSE(is_active("00000000-0000-4000-8000-000000000000"));
    disable_client();
    EXPECT_FALSE(is_active(client_id_));
}

TEST_F(PgApiKeyLookupTest, LockedClientsTableIsABackendErrorNotAHang)
{
    const auto hash = insert_key("read", true, "NULL");
    pqxx::connection locker(db::connection_string_from_env());
    pqxx::work lock(locker);
    lock.exec("LOCK TABLE clients IN ACCESS EXCLUSIVE MODE");

    const auto start = std::chrono::steady_clock::now();
    EXPECT_THROW(lookup_(hash), auth::ApiKeyBackendError);
    EXPECT_THROW(auth::make_pg_client_check(pool_)(client_id_), auth::ClientBackendError);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(6));
}

TEST_F(PgApiKeyLookupTest, ExpiredKeyIsNotFound)
{
    EXPECT_FALSE(lookup_(insert_key("read", true, "now() - interval '1 minute'")));
}

TEST_F(PgApiKeyLookupTest, FutureExpiryIsReturned)
{
    const auto rec = lookup_(insert_key("read", true, "now() + interval '1 hour'"));
    ASSERT_TRUE(rec);
    ASSERT_TRUE(rec->expires_at);
    const auto left = *rec->expires_at - std::chrono::system_clock::now();
    EXPECT_GT(left, std::chrono::minutes(59));
    EXPECT_LE(left, std::chrono::minutes(61));
}

TEST(PgApiKeyLookupOutageTest, DatabaseFailureIsABackendError)
{
    db::PoolConfig cfg;
    cfg.connection_string = db::connection_string_from_env();
    cfg.min_connections = 1;
    cfg.max_connections = 1;
    cfg.acquire_timeout = std::chrono::milliseconds(200);
    std::shared_ptr<db::PgPool> pool;
    try
    {
        pool = std::make_shared<db::PgPool>(cfg);
    }
    catch (const std::exception &)
    {
        GTEST_SKIP() << "Postgres not reachable";
    }

    auto held = pool->acquire(); // exhaust the pool
    const auto lookup = auth::make_pg_api_key_lookup(pool);
    EXPECT_THROW(lookup(auth::ApiKeyValidator::hash_key("x")), auth::ApiKeyBackendError);
    EXPECT_THROW(auth::make_pg_client_check(pool)("00000000-0000-4000-8000-000000000000"),
                 auth::ClientBackendError);
}
