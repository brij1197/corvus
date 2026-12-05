#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace corvus::gateway
{
    class BlockingExecutor
    {
    public:
        BlockingExecutor(std::size_t threads, std::size_t max_queued);
        ~BlockingExecutor();

        BlockingExecutor(const BlockingExecutor &) = delete;
        BlockingExecutor &operator=(const BlockingExecutor &) = delete;

        bool try_submit(std::function<void()> task);

        bool on_worker_thread() const;

        std::size_t threads() const noexcept { return workers_.size(); }
        std::size_t queued() const;
        std::size_t max_queued() const noexcept { return max_queued_; }

        std::size_t busy() const noexcept { return busy_.load(); }

        std::uint64_t rejected() const noexcept { return rejected_.load(); }

    private:
        void run();

        const std::size_t max_queued_;
        mutable std::mutex mutex_;
        std::condition_variable cv_;
        std::deque<std::function<void()>> queue_;
        bool stopping_{false};
        std::atomic<std::size_t> busy_{0};
        std::atomic<std::uint64_t> rejected_{0};
        std::vector<std::thread> workers_;
    };
} // namespace corvus::gateway