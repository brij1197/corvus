#include "corvus/eventbus/outbox.h"
#include "corvus/eventbus/outbox_relay.h"
#include "corvus/db/redis_connection.h"
#include <arpa/inet.h>
#include <cstdlib>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <set>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace corvus;
using namespace corvus::eventbus;

namespace
{
    const std::string kClient = "33333333-3333-4333-8333-333333333333";

    NewEvent event_named(const std::string &name)
    {
        NewEvent e;
        e.type = "resource.created";
        e.client_id = kClient;
        e.correlation_id = "req-1";
        e.actor = "apikey:k";
        e.payload = {{"name", name}};
        return e;
    }

    db::RedisConfig unreachable_redis()
    {
        db::RedisConfig config;
        config.host = "127.0.0.1";
        config.port = 1;
        config.connect_timeout_ms = 200;
        return config;
    }
} // namespace

// Runs against its own copy of event_outbox, so nothing else publishes its rows.
class OutboxRelayTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const auto suffix = std::to_string(std::random_device{}());
        const auto base = db::connection_string_from_env();
        try
        {
            redis_ = std::make_unique<db::RedisConnection>(db::redis_config_from_env());
            admin_ = std::make_unique<pqxx::connection>(base);
        }
        catch (const std::exception &e)
        {
            GTEST_SKIP() << "needs Postgres and Redis: " << e.what();
        }

        schema_ = "relay_test_" + suffix;
        stream_ = "corvus:test:events:" + suffix;
        pqxx::work txn(*admin_);
        txn.exec("CREATE SCHEMA " + schema_);
        txn.exec("CREATE TABLE " + schema_ + ".event_outbox (LIKE public.event_outbox INCLUDING ALL)");
        txn.commit();

        db::PoolConfig config;
        config.connection_string = base + " options='-c search_path=" + schema_ + "'";
        config.min_connections = 1;
        config.max_connections = 4;
        pool_ = std::make_shared<db::PgPool>(config);
    }

    void TearDown() override
    {
        if (!pool_)
            return;
        pool_.reset();
        pqxx::work txn(*admin_);
        txn.exec("DROP SCHEMA " + schema_ + " CASCADE");
        txn.commit();
        redis_->del(stream_);
        redis_->del(stream_ + ":broken");
    }

    void enqueue_all(const std::vector<std::string> &names, const std::string &stream = "")
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        for (const auto &name : names)
            enqueue(txn, stream.empty() ? stream_ : stream, event_named(name));
        txn.commit();
    }

    OutboxRelay relay(std::size_t batch = 100)
    {
        return OutboxRelay(pool_, EventProducer(db::redis_config_from_env()), batch);
    }

    std::vector<Event> published()
    {
        auto *ctx = redisConnect(db::redis_config_from_env().host.c_str(),
                                 db::redis_config_from_env().port);
        auto *reply = static_cast<redisReply *>(
            redisCommand(ctx, "XRANGE %s - +", stream_.c_str()));
        std::vector<Event> events;
        for (std::size_t i = 0; i < reply->elements; ++i)
        {
            const auto *entry = reply->element[i]->element[1];
            Fields fields;
            for (std::size_t f = 0; f + 1 < entry->elements; f += 2)
                fields.emplace_back(entry->element[f]->str, entry->element[f + 1]->str);
            events.push_back(from_fields(fields));
        }
        freeReplyObject(reply);
        redisFree(ctx);
        return events;
    }

    std::vector<std::string> published_names()
    {
        std::vector<std::string> names;
        for (const auto &e : published())
            names.push_back(e.payload.at("name").get<std::string>());
        return names;
    }

    std::string schema_;
    std::string stream_;
    std::unique_ptr<pqxx::connection> admin_;
    std::unique_ptr<db::RedisConnection> redis_;
    std::shared_ptr<db::PgPool> pool_;
};

TEST_F(OutboxRelayTest, PublishesACommittedEventAndClearsIt)
{
    enqueue_all({"web-01"});
    auto r = relay();
    EXPECT_EQ(r.publish_pending(), 1u);

    const auto events = published();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].type, "resource.created");
    EXPECT_EQ(events[0].client_id, kClient);
    EXPECT_EQ(events[0].correlation_id, "req-1");
    EXPECT_EQ(events[0].actor, "apikey:k");
    EXPECT_EQ(events[0].payload, (nlohmann::json{{"name", "web-01"}}));
    EXPECT_EQ(events[0].id.size(), 36u);
    EXPECT_EQ(events[0].occurred_at.size(), std::string("2026-12-21T09:30:12.345678Z").size());

    EXPECT_EQ(read_backlog(*pool_).pending, 0);
    EXPECT_EQ(r.publish_pending(), 0u);
    EXPECT_EQ(published().size(), 1u);
}

TEST_F(OutboxRelayTest, RolledBackEventIsNeverPublished)
{
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        enqueue(txn, stream_, event_named("ghost"));
    }
    EXPECT_EQ(relay().publish_pending(), 0u);
    EXPECT_TRUE(published().empty());
}

TEST_F(OutboxRelayTest, WorksThroughSeveralBatchesInOrder)
{
    enqueue_all({"a", "b", "c", "d", "e"});
    EXPECT_EQ(relay(2).publish_pending(), 5u);
    EXPECT_EQ(published_names(), (std::vector<std::string>{"a", "b", "c", "d", "e"}));
}

TEST_F(OutboxRelayTest, EventsWaitWhileRedisIsDown)
{
    enqueue_all({"a", "b"});
    OutboxRelay down(pool_, EventProducer(unreachable_redis()));
    EXPECT_THROW(down.publish_pending(), db::RedisConfigError);
    EXPECT_EQ(read_backlog(*pool_).pending, 2);

    EXPECT_EQ(relay().publish_pending(), 2u);
    EXPECT_EQ(published_names(), (std::vector<std::string>{"a", "b"}));
}

TEST_F(OutboxRelayTest, SendsNothingToARedisThatDoesNotAnswer)
{
    // Accepts connections but never replies, like a frozen Redis.
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    ASSERT_EQ(bind(server, reinterpret_cast<sockaddr *>(&addr), len), 0);
    ASSERT_EQ(listen(server, 1), 0);
    ASSERT_EQ(getsockname(server, reinterpret_cast<sockaddr *>(&addr), &len), 0);

    db::RedisConfig frozen;
    frozen.host = "127.0.0.1";
    frozen.port = ntohs(addr.sin_port);
    frozen.command_timeout_ms = 200;

    enqueue_all({"a"});
    OutboxRelay r(pool_, EventProducer(frozen));
    // PublishError here would mean the events had already been sent.
    EXPECT_THROW(r.publish_pending(), db::RedisCommandError);
    EXPECT_EQ(read_backlog(*pool_).pending, 1);
    close(server);
}

TEST_F(OutboxRelayTest, KeepsOnlyTheEventsRedisRejected)
{
    const auto broken = stream_ + ":broken";
    redis_->set(broken, "not a stream", 60);
    enqueue_all({"a"});
    enqueue_all({"stuck"}, broken);
    enqueue_all({"b"});

    std::map<std::string, std::size_t> observed;
    auto r = relay();
    r.set_observer([&](std::string_view stream, std::size_t n)
                   { observed[std::string(stream)] += n; });
    EXPECT_THROW(r.publish_pending(), PublishError);

    EXPECT_EQ(published_names(), (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(observed, (std::map<std::string, std::size_t>{{stream_, 2}}));
    EXPECT_EQ(read_backlog(*pool_).pending, 1);

    redis_->del(broken);
    EXPECT_EQ(r.publish_pending(), 1u);
}

TEST_F(OutboxRelayTest, ConcurrentRelaysPublishEachEventOnce)
{
    std::vector<std::string> names;
    for (int i = 0; i < 300; ++i)
        names.push_back("n" + std::to_string(i));
    enqueue_all(names);

    std::vector<std::thread> relays;
    for (int i = 0; i < 3; ++i)
        relays.emplace_back([this]
                            { relay(7).publish_pending(); });
    for (auto &t : relays)
        t.join();
    // A relay may stop early while another still holds the last rows.
    relay().publish_pending();

    const auto out = published_names();
    EXPECT_EQ(out.size(), names.size());
    EXPECT_EQ(std::set<std::string>(out.begin(), out.end()).size(), names.size());
}

TEST_F(OutboxRelayTest, BacklogReportsCountAndAge)
{
    EXPECT_EQ(read_backlog(*pool_).pending, 0);
    EXPECT_EQ(read_backlog(*pool_).oldest_age_seconds, 0);

    enqueue_all({"a", "b"});
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        txn.exec("UPDATE event_outbox SET occurred_at = now() - interval '90 s' "
                 "WHERE sequence = (SELECT min(sequence) FROM event_outbox)");
        txn.commit();
    }
    const auto backlog = read_backlog(*pool_);
    EXPECT_EQ(backlog.pending, 2);
    EXPECT_NEAR(backlog.oldest_age_seconds, 90, 5);
}

// One of these reaching the relay would block every event behind it.
TEST_F(OutboxRelayTest, OutboxRejectsEventsTheRelayCouldNotEncode)
{
    auto no_type = event_named("x");
    no_type.type.clear();
    auto no_correlation = event_named("x");
    no_correlation.correlation_id.clear();
    auto bad_version = event_named("x");
    bad_version.version = 0;
    auto bad_payload = event_named("x");
    bad_payload.payload = nlohmann::json::array();

    for (const auto &event : {no_type, no_correlation, bad_version, bad_payload})
    {
        auto conn = pool_->acquire();
        pqxx::work txn(conn.get());
        EXPECT_THROW(enqueue(txn, stream_, event), pqxx::check_violation);
    }
}

TEST_F(OutboxRelayTest, PipelineReportsCommandsLeftWithoutAReply)
{
    const auto replies = redis_->pipeline({{"PING"}, {"NOSUCHCOMMAND"}, {"QUIT"}, {"PING"}});
    ASSERT_EQ(replies.size(), 4u);
    EXPECT_TRUE(replies[0].ok);
    EXPECT_FALSE(replies[1].ok);
    EXPECT_TRUE(replies[2].ok);
    EXPECT_FALSE(replies[3].ok);
    EXPECT_NE(replies[3].text.find("connection lost"), std::string::npos) << replies[3].text;
    redis_ = std::make_unique<db::RedisConnection>(db::redis_config_from_env());
}

TEST(EventsRedisConfigTest, HostIsRequired)
{
    unsetenv("CORVUS_EVENTS_REDIS_HOST");
    EXPECT_THROW(events_redis_config_from_env(), db::RedisConfigError);
}

TEST(EventsRedisConfigTest, ReadsItsOwnVariables)
{
    setenv("CORVUS_EVENTS_REDIS_HOST", "events", 1);
    setenv("CORVUS_EVENTS_REDIS_PORT", "6400", 1);
    const auto config = events_redis_config_from_env();
    EXPECT_EQ(config.host, "events");
    EXPECT_EQ(config.port, 6400);

    setenv("CORVUS_EVENTS_REDIS_PORT", "nope", 1);
    EXPECT_THROW(events_redis_config_from_env(), db::RedisConfigError);
    unsetenv("CORVUS_EVENTS_REDIS_HOST");
    unsetenv("CORVUS_EVENTS_REDIS_PORT");
}
