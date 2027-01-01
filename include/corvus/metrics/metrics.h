#pragma once
#include <prometheus/counter.h>
#include <prometheus/family.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>
#include <prometheus/metric_family.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace corvus::metrics
{
    inline constexpr const char *kContentType = "text/plain; version=0.0.4; charset=utf-8";

    inline constexpr const char *kUnmatchedEndpoint = "unmatched";

    struct ResourceCount
    {
        std::string kind;
        std::string status;
        double count{0};
    };

    struct Sample
    {
        prometheus::Labels labels;
        double value{0};
    };

    using Sampler = std::function<std::vector<Sample>()>;

    inline constexpr std::size_t kMaxResourceSeries = 100;

    class Metrics
    {
    public:
        explicit Metrics(const std::string &version);

        /// Records one finished HTTP request.
        /// @param endpoint  the matched route pattern, e.g. "/v1/resources/{id}";
        ///                  empty means no route matched.
        void observe_http_request(std::string_view method,
                                  std::string_view endpoint,
                                  int status,
                                  double seconds);

        /// One resource-service call. outcome: ok, not_found, conflict,
        /// invalid or error.
        void observe_resource_operation(std::string_view operation,
                                        std::string_view outcome,
                                        double seconds);

        /// One cache lookup. prefix names the cache, e.g. "resource" or "apikeys".
        void record_cache_hit(std::string_view prefix);
        void record_cache_miss(std::string_view prefix);
        void record_cache_error(std::string_view prefix);

        void observe_db_acquire(double seconds, std::string_view outcome);

        void set_resource_counts(std::vector<ResourceCount> counts, double unix_time);

        void set_outbox_backlog(double pending, double oldest_age_seconds);

        void record_events_published(std::string_view stream, std::size_t events);

        void add_sampled_gauge(std::string name, std::string help, Sampler sampler);
        void add_sampled_counter(std::string name, std::string help, Sampler sampler);

        std::string serialize() const;

        prometheus::Registry &registry() noexcept { return *registry_; }

    private:
        struct Sampled
        {
            std::string name;
            std::string help;
            prometheus::MetricType type;
            Sampler sampler;
        };

        std::vector<prometheus::MetricFamily> collect_sampled() const;

        std::shared_ptr<prometheus::Registry> registry_;
        prometheus::Family<prometheus::Counter> &http_requests_;
        prometheus::Family<prometheus::Histogram> &http_duration_;
        prometheus::Family<prometheus::Histogram> &resource_ops_;
        prometheus::Family<prometheus::Counter> &cache_hits_;
        prometheus::Family<prometheus::Counter> &cache_misses_;
        prometheus::Family<prometheus::Counter> &cache_errors_;
        prometheus::Family<prometheus::Histogram> &db_acquire_;
        prometheus::Family<prometheus::Gauge> &resources_;
        prometheus::Gauge &resources_refreshed_;
        prometheus::Gauge &outbox_pending_;
        prometheus::Gauge &outbox_oldest_age_;
        prometheus::Family<prometheus::Counter> &events_published_;

        std::mutex resources_mutex_;
        std::map<std::pair<std::string, std::string>, prometheus::Gauge *> resource_series_;

        mutable std::mutex sampled_mutex_;
        std::vector<Sampled> sampled_;
    };

    std::vector<ResourceCount> cap_resource_series(std::vector<ResourceCount> counts,
                                                   std::size_t max_series = kMaxResourceSeries);

    /// The endpoint label for a matched route pattern. Empty patterns and the
    /// catch-all 404 routes ("/{a}", "/{a}/{b}", ...) become "unmatched"
    std::string endpoint_label(std::string_view pattern);

    /// Known methods pass through; anything else becomes "OTHER", so a client
    /// can't create series by inventing method names.
    std::string normalize_method(std::string_view method);

} // namespace corvus::metrics