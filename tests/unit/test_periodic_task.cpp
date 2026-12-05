#include <gtest/gtest.h>
#include "corvus/metrics/periodic_task.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

using corvus::metrics::PeriodicTask;
using namespace std::chrono_literals;

namespace
{
    template <typename Pred>
    bool eventually(Pred pred, std::chrono::milliseconds limit = 2000ms)
    {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (pred())
                return true;
            std::this_thread::sleep_for(5ms);
        }
        return pred();
    }
} // namespace

TEST(PeriodicTaskTest, RunsImmediatelyThenRepeats)
{
    std::atomic<int> runs{0};
    PeriodicTask task(20ms, [&]
                      { ++runs; });
    EXPECT_TRUE(eventually([&]
                           { return runs >= 1; },
                           200ms))
        << "first run should not wait a whole interval";
    EXPECT_TRUE(eventually([&]
                           { return runs >= 3; }));
}

TEST(PeriodicTaskTest, KeepsRunningAfterAnException)
{
    std::atomic<int> runs{0}, errors{0};
    PeriodicTask task(
        10ms, [&]
        { ++runs; throw std::runtime_error("db down"); },
        [&](const std::exception &e)
        { EXPECT_STREQ(e.what(), "db down"); ++errors; });
    EXPECT_TRUE(eventually([&]
                           { return runs >= 3 && errors >= 3; }));
}

TEST(PeriodicTaskTest, StopsPromptlyEvenWithALongInterval)
{
    std::atomic<int> runs{0};
    const auto start = std::chrono::steady_clock::now();
    {
        PeriodicTask task(1h, [&]
                          { ++runs; });
        ASSERT_TRUE(eventually([&]
                               { return runs == 1; }));
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
    EXPECT_EQ(runs, 1);
}
