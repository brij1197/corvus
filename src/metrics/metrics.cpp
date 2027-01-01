#include "corvus/metrics/metrics.h"
#include <prometheus/text_serializer.h>
#include <algorithm>
#include <array>

namespace corvus::metrics
{
    namespace
    {
        const prometheus::Histogram::BucketBoundaries kLatencyBuckets{
            0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0};

        const prometheus::Histogram::BucketBoundaries kAcquireBuckets{
            0.0001, 0.0005, 0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 1.0, 2.5, 5.0};

        double non_negative(double seconds) { return seconds < 0 ? 0 : seconds; }
    } // namespace

    std::string normalize_method(std::string_view method)
    {
        static constexpr std::array<std::string_view, 7> kKnown{
            "GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"};
        for (const auto known : kKnown)
            if (method == known)
                return std::string(known);
        return "OTHER";
    }

    std::string endpoint_label(std::string_view pattern)
    {
        if (pattern.empty() || pattern.rfind("/{", 0) == 0)
            return kUnmatchedEndpoint;
        return std::string(pattern);
    }

    Metrics::Metrics(const std::string &version)
        : registry_(std::make_shared<prometheus::Registry>()),
          http_requests_(prometheus::BuildCounter()
                             .Name("http_requests_total")
                             .Help("HTTP requests handled, by endpoint, method and status.")
                             .Register(*registry_)),
          http_duration_(prometheus::BuildHistogram()
                             .Name("http_request_duration_seconds")
                             .Help("Time from receiving a request to sending its response.")
                             .Register(*registry_)),
          resource_ops_(prometheus::BuildHistogram()
                            .Name("corvus_resource_operation_duration_seconds")
                            .Help("Resource service calls, by operation and outcome.")
                            .Register(*registry_)),
          cache_hits_(prometheus::BuildCounter()
                          .Name("cache_hits_total")
                          .Help("Cache lookups answered from Redis, by key prefix.")
                          .Register(*registry_)),
          cache_misses_(prometheus::BuildCounter()
                            .Name("cache_misses_total")
                            .Help("Cache lookups that found nothing, by key prefix.")
                            .Register(*registry_)),
          cache_errors_(prometheus::BuildCounter()
                            .Name("cache_errors_total")
                            .Help("Cache lookups Redis couldn't answer, by key prefix.")
                            .Register(*registry_)),
          db_acquire_(prometheus::BuildHistogram()
                          .Name("corvus_db_pool_acquire_duration_seconds")
                          .Help("Time spent waiting for a Postgres connection, by outcome.")
                          .Register(*registry_)),
          resources_(prometheus::BuildGauge()
                         .Name("corvus_managed_resources")
                         .Help("Resources across all tenants, by kind and status. "
                               "Refreshed periodically, not on every scrape.")
                         .Register(*registry_)),
          resources_refreshed_(prometheus::BuildGauge()
                                   .Name("corvus_managed_resources_refreshed_timestamp_seconds")
                                   .Help("Unix time corvus_managed_resources was last refreshed.")
                                   .Register(*registry_)
                                   .Add({})),
          outbox_pending_(prometheus::BuildGauge()
                              .Name("corvus_event_outbox_pending")
                              .Help("Events waiting in the outbox to be published.")
                              .Register(*registry_)
                              .Add({})),
          outbox_oldest_age_(prometheus::BuildGauge()
                                 .Name("corvus_event_outbox_oldest_age_seconds")
                                 .Help("Age of the oldest event in the outbox; 0 when it is empty.")
                                 .Register(*registry_)
                                 .Add({})),
          events_published_(prometheus::BuildCounter()
                                .Name("corvus_events_published_total")
                                .Help("Events published to Redis, by stream.")
                                .Register(*registry_))
    {
        prometheus::BuildGauge()
            .Name("corvus_build_info")
            .Help("Always 1; the version label identifies the running build.")
            .Register(*registry_)
            .Add({{"version", version}})
            .Set(1);
    }

    void Metrics::observe_http_request(std::string_view method,
                                       std::string_view endpoint,
                                       int status,
                                       double seconds)
    {
        const prometheus::Labels labels{
            {"endpoint", endpoint_label(endpoint)},
            {"method", normalize_method(method)},
            {"status", std::to_string(status)}};

        http_requests_.Add(labels).Increment();
        http_duration_.Add(labels, kLatencyBuckets).Observe(seconds < 0 ? 0 : seconds);
    }

    void Metrics::observe_resource_operation(std::string_view operation,
                                             std::string_view outcome,
                                             double seconds)
    {
        resource_ops_
            .Add({{"operation", std::string(operation)}, {"outcome", std::string(outcome)}},
                 kLatencyBuckets)
            .Observe(non_negative(seconds));
    }

    void Metrics::record_cache_hit(std::string_view prefix)
    {
        cache_hits_.Add({{"prefix", std::string(prefix)}}).Increment();
    }

    void Metrics::record_cache_miss(std::string_view prefix)
    {
        cache_misses_.Add({{"prefix", std::string(prefix)}}).Increment();
    }

    void Metrics::record_cache_error(std::string_view prefix)
    {
        cache_errors_.Add({{"prefix", std::string(prefix)}}).Increment();
    }

    void Metrics::observe_db_acquire(double seconds, std::string_view outcome)
    {
        db_acquire_.Add({{"outcome", std::string(outcome)}}, kAcquireBuckets)
            .Observe(non_negative(seconds));
    }

    std::vector<ResourceCount> cap_resource_series(std::vector<ResourceCount> counts,
                                                   std::size_t max_series)
    {
        if (counts.size() <= max_series || max_series == 0)
            return counts;

        std::sort(counts.begin(), counts.end(), [](const ResourceCount &a, const ResourceCount &b)
                  {
                      if (a.count != b.count)
                          return a.count > b.count;
                      return std::tie(a.kind, a.status) < std::tie(b.kind, b.status); });

        ResourceCount other{"other", "other", 0};
        for (std::size_t i = max_series - 1; i < counts.size(); ++i)
            other.count += counts[i].count;
        counts.resize(max_series - 1);

        const auto existing = std::find_if(counts.begin(), counts.end(), [](const ResourceCount &c)
                                           { return c.kind == "other" && c.status == "other"; });
        if (existing != counts.end())
            existing->count += other.count;
        else
            counts.push_back(std::move(other));
        return counts;
    }

    void Metrics::set_resource_counts(std::vector<ResourceCount> counts, double unix_time)
    {
        counts = cap_resource_series(std::move(counts));

        std::lock_guard<std::mutex> lock(resources_mutex_);
        std::map<std::pair<std::string, std::string>, prometheus::Gauge *> next;
        for (const auto &c : counts)
        {
            auto key = std::make_pair(c.kind, c.status);
            auto &gauge = resources_.Add({{"kind", c.kind}, {"status", c.status}});
            gauge.Set(c.count);
            next.emplace(std::move(key), &gauge);
        }
        for (const auto &[key, gauge] : resource_series_)
            if (!next.count(key))
                resources_.Remove(gauge);
        resource_series_ = std::move(next);
        resources_refreshed_.Set(unix_time);
    }

    void Metrics::set_outbox_backlog(double pending, double oldest_age_seconds)
    {
        outbox_pending_.Set(pending);
        outbox_oldest_age_.Set(oldest_age_seconds);
    }

    void Metrics::record_events_published(std::string_view stream, std::size_t events)
    {
        events_published_.Add({{"stream", std::string(stream)}})
            .Increment(static_cast<double>(events));
    }

    void Metrics::add_sampled_gauge(std::string name, std::string help, Sampler sampler)
    {
        std::lock_guard<std::mutex> lock(sampled_mutex_);
        sampled_.push_back({std::move(name), std::move(help), prometheus::MetricType::Gauge,
                            std::move(sampler)});
    }

    void Metrics::add_sampled_counter(std::string name, std::string help, Sampler sampler)
    {
        std::lock_guard<std::mutex> lock(sampled_mutex_);
        sampled_.push_back({std::move(name), std::move(help), prometheus::MetricType::Counter,
                            std::move(sampler)});
    }

    std::vector<prometheus::MetricFamily> Metrics::collect_sampled() const
    {
        std::lock_guard<std::mutex> lock(sampled_mutex_);
        std::vector<prometheus::MetricFamily> out;
        for (const auto &s : sampled_)
        {
            std::vector<Sample> samples;
            try
            {
                samples = s.sampler();
            }
            catch (...)
            {
                continue;
            }

            prometheus::MetricFamily family;
            family.name = s.name;
            family.help = s.help;
            family.type = s.type;
            for (const auto &sample : samples)
            {
                prometheus::ClientMetric m;
                for (const auto &[k, v] : sample.labels)
                    m.label.push_back({k, v});
                if (s.type == prometheus::MetricType::Counter)
                    m.counter.value = sample.value;
                else
                    m.gauge.value = sample.value;
                family.metric.push_back(std::move(m));
            }
            out.push_back(std::move(family));
        }
        return out;
    }

    std::string Metrics::serialize() const
    {
        auto families = registry_->Collect();
        auto sampled = collect_sampled();
        families.insert(families.end(),
                        std::make_move_iterator(sampled.begin()),
                        std::make_move_iterator(sampled.end()));
        return prometheus::TextSerializer().Serialize(families);
    }
} // namespace corvus::metrics