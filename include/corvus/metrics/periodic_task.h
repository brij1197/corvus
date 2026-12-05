#pragma once
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace corvus::metrics
{
    class PeriodicTask
    {
    public:
        PeriodicTask(std::chrono::milliseconds interval,
                     std::function<void()> task,
                     std::function<void(const std::exception &)> on_error = {});
        ~PeriodicTask();

        PeriodicTask(const PeriodicTask &) = delete;
        PeriodicTask &operator=(const PeriodicTask &) = delete;

    private:
        void run();

        const std::chrono::milliseconds interval_;
        std::function<void()> task_;
        std::function<void(const std::exception &)> on_error_;
        std::mutex mutex_;
        std::condition_variable cv_;
        bool stopping_{false};
        std::thread thread_;
    };
} // namespace corvus::metrics
