#include "corvus/metrics/periodic_task.h"

namespace corvus::metrics
{
    PeriodicTask::PeriodicTask(std::chrono::milliseconds interval,
                               std::function<void()> task,
                               std::function<void(const std::exception &)> on_error)
        : interval_(interval), task_(std::move(task)), on_error_(std::move(on_error)),
          thread_([this]
                  { run(); })
    {
    }

    PeriodicTask::~PeriodicTask()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }

    void PeriodicTask::run()
    {
        for (;;)
        {
            try
            {
                task_();
            }
            catch (const std::exception &e)
            {
                if (on_error_)
                    on_error_(e);
            }
            catch (...)
            {
            }

            std::unique_lock<std::mutex> lock(mutex_);
            if (cv_.wait_for(lock, interval_, [this]
                             { return stopping_; }))
                return;
        }
    }
} // namespace corvus::metrics
