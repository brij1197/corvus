#pragma once
#include "corvus/db/redis_connection.h"
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace corvus::db
{
    enum class CacheLookup
    {
        hit,
        miss,
        error,
    };

    using CacheLookupObserver = std::function<void(std::string_view prefix, CacheLookup)>;

    struct CacheConfig
    {
        int default_ttl_seconds{300};
        std::string key_prefix{"corvus:"};
        int version_ttl_seconds{600};
        CacheLookupObserver on_lookup{};
    };

    std::string_view cache_key_prefix(std::string_view key);

    class CacheAside
    {
    public:
        using FetchFn = std::function<std::optional<std::string>()>;

        explicit CacheAside(RedisConnection &redis,
                            CacheConfig config = {});

        std::optional<std::string> get_or_fetch(const std::string &key,
                                                FetchFn fetch,
                                                int ttl_seconds = -1);

        std::optional<std::string> get(const std::string &key);

        bool put(const std::string &key, const std::string &value, int ttl_seconds = -1);

        bool invalidate(const std::string &key);

        void invalidate_prefix(const std::string &prefix);

        bool exists(const std::string &key);

        std::optional<std::string> version(const std::string &key);

        bool put_if_version(const std::string &key,
                            const std::string &expected_version,
                            const std::string &value,
                            int ttl_seconds = -1);

        bool invalidate_versioned(const std::string &key);

        std::string version_key(const std::string &key) const;

        const CacheConfig &config() const noexcept { return config_; }

        std::string make_key(const std::string &key) const;

    private:
        int effective_ttl(int ttl_seconds) const noexcept
        {
            return (ttl_seconds < 0) ? config_.default_ttl_seconds : ttl_seconds;
        }

        bool ensure_connected_locked();

        static constexpr std::chrono::seconds kReconnectBackoff{1};

        RedisConnection &redis_;
        CacheConfig config_;

        std::mutex mutex_;
        std::chrono::steady_clock::time_point next_reconnect_{};
    };

} // namespace corvus::db