#include "corvus/eventbus/event_consumer.h"
#include "corvus/eventbus/event_producer.h"
#include <gtest/gtest.h>
#include <random>
#include <stdexcept>

using namespace corvus;
using namespace corvus::eventbus;

class EventConsumerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        try
        {
            redis_ = std::make_unique<db::RedisConnection>(db::redis_config_from_env());
        }
        catch (const std::exception &e)
        {
            GTEST_SKIP() << "needs Redis: " << e.what();
        }
        stream_ = "corvus:test:consumer:" + std::to_string(std::random_device{}());
    }

    void TearDown() override
    {
        if (redis_)
            redis_->del(stream_);
    }

    void publish(const std::vector<std::string> &names)
    {
        std::vector<OutgoingEvent> events;
        for (const auto &name : names)
        {
            Event e;
            e.id = "id-" + name;
            e.sequence = 1;
            e.type = "resource.created";
            e.occurred_at = "2026-12-21T09:30:12.345678Z";
            e.client_id = "client";
            e.correlation_id = "req-1";
            e.payload = {{"name", name}};
            events.push_back({stream_, e});
        }
        EventProducer producer(db::redis_config_from_env());
        for (const auto &result : producer.publish(events))
            ASSERT_TRUE(result.ok()) << result.error;
    }

    ConsumerConfig config(const std::string &name = "worker-1", const std::string &group = "audit")
    {
        ConsumerConfig c;
        c.redis = db::redis_config_from_env();
        c.stream = stream_;
        c.group = group;
        c.name = name;
        c.wait = std::chrono::milliseconds(50);
        return c;
    }

    // A handler that records the names of the events it gets.
    static EventConsumer::Handler record(std::vector<std::string> &names)
    {
        return [&names](const Event &e)
        { names.push_back(e.payload.at("name").get<std::string>()); };
    }

    // Events received by the group but not marked done.
    long long pending(const std::string &group = "audit")
    {
        return redis_->execute({"XPENDING", stream_, group})->element[0]->integer;
    }

    std::string stream_;
    std::unique_ptr<db::RedisConnection> redis_;
};

TEST_F(EventConsumerTest, HandlesEachEventOnceAndMarksItDone)
{
    std::vector<std::string> seen;
    EventConsumer consumer(config(), record(seen));
    publish({"a", "b"});

    const auto result = consumer.poll();
    EXPECT_EQ(result.processed, 2u);
    EXPECT_TRUE(result.failed.empty());
    EXPECT_EQ(seen, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(pending(), 0);

    EXPECT_EQ(consumer.poll().processed, 0u);
    EXPECT_EQ(seen.size(), 2u);
}

TEST_F(EventConsumerTest, NewGroupStartsAtTheOldestEvent)
{
    publish({"before the group existed"});
    std::vector<std::string> seen;
    EventConsumer(config(), record(seen)).poll();
    EXPECT_EQ(seen, (std::vector<std::string>{"before the group existed"}));
}

TEST_F(EventConsumerTest, RestartedWorkerContinuesWhereTheGroupStopped)
{
    std::vector<std::string> seen;
    publish({"a"});
    EventConsumer(config(), record(seen)).poll();
    publish({"b"});
    EventConsumer(config(), record(seen)).poll();
    EXPECT_EQ(seen, (std::vector<std::string>{"a", "b"}));
}

TEST_F(EventConsumerTest, FailedEventStaysPendingAndTheRestContinue)
{
    std::vector<std::string> seen;
    EventConsumer consumer(config(), [&](const Event &e)
                           {
        if (e.payload.at("name") == "bad")
            throw std::runtime_error("handler failed");
        record(seen)(e); });
    publish({"a", "bad", "b"});

    const auto result = consumer.poll();
    EXPECT_EQ(result.processed, 2u);
    ASSERT_EQ(result.failed.size(), 1u);
    EXPECT_EQ(result.failed[0].error, "handler failed");
    EXPECT_FALSE(result.failed[0].entry_id.empty());
    EXPECT_EQ(seen, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(pending(), 1);
}

TEST_F(EventConsumerTest, EntryThatIsNotAnEventCountsAsFailed)
{
    redis_->execute({"XADD", stream_, "*", "hello", "world"});
    publish({"a"});
    std::vector<std::string> seen;
    const auto result = EventConsumer(config(), record(seen)).poll();
    EXPECT_EQ(result.processed, 1u);
    EXPECT_EQ(result.failed.size(), 1u);
    EXPECT_EQ(pending(), 1);
}

TEST_F(EventConsumerTest, WorkersInOneGroupShareTheEvents)
{
    publish({"a", "b", "c", "d"});
    std::vector<std::string> first, second;
    auto config_1 = config("worker-1");
    auto config_2 = config("worker-2");
    config_1.batch_size = config_2.batch_size = 2;

    EventConsumer(config_1, record(first)).poll();
    EventConsumer(config_2, record(second)).poll();
    EXPECT_EQ(first, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(second, (std::vector<std::string>{"c", "d"}));
}

TEST_F(EventConsumerTest, EveryGroupSeesEveryEvent)
{
    publish({"a", "b"});
    std::vector<std::string> audit, notifications;
    EventConsumer(config("worker-1", "audit"), record(audit)).poll();
    EventConsumer(config("worker-1", "notifications"), record(notifications)).poll();
    EXPECT_EQ(audit, notifications);
    EXPECT_EQ(audit.size(), 2u);
}

TEST_F(EventConsumerTest, WaitingLongerThanTheCommandTimeoutIsNotAnError)
{
    auto c = config();
    c.redis.command_timeout_ms = 100;
    c.wait = std::chrono::milliseconds(400);
    std::vector<std::string> seen;
    EventConsumer consumer(c, record(seen));
    EXPECT_NO_THROW(EXPECT_EQ(consumer.poll().processed, 0u));
}

TEST_F(EventConsumerTest, RecoversWhenTheStreamAndGroupAreDeleted)
{
    std::vector<std::string> seen;
    EventConsumer consumer(config(), record(seen));
    consumer.poll();
    redis_->del(stream_);

    EXPECT_THROW(consumer.poll(), db::RedisCommandError);
    publish({"a"});
    EXPECT_EQ(consumer.poll().processed, 1u);
}

TEST_F(EventConsumerTest, RedisDownIsReportedByPollNotByTheConstructor)
{
    auto c = config();
    c.redis.host = "127.0.0.1";
    c.redis.port = 1;
    std::vector<std::string> seen;
    EventConsumer consumer(c, record(seen));
    EXPECT_THROW(consumer.poll(), db::RedisConfigError);
}
