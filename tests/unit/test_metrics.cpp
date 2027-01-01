#include <gtest/gtest.h>
#include "corvus/metrics/metrics.h"

using corvus::metrics::Metrics;

namespace
{
    bool contains(const std::string &text, const std::string &needle)
    {
        return text.find(needle) != std::string::npos;
    }
} // namespace

TEST(MetricsTest, ExposesBuildInfo)
{
    Metrics m("1.2.3");
    EXPECT_TRUE(contains(m.serialize(), "corvus_build_info{version=\"1.2.3\"} 1"));
}

TEST(MetricsTest, CountsRequestsByEndpointMethodAndStatus)
{
    Metrics m("test");
    m.observe_http_request("GET", "/v1/resources/{id}", 200, 0.01);
    m.observe_http_request("GET", "/v1/resources/{id}", 200, 0.02);
    m.observe_http_request("GET", "/v1/resources/{id}", 404, 0.01);
    m.observe_http_request("POST", "/v1/resources", 201, 0.01);

    const auto out = m.serialize();
    EXPECT_TRUE(contains(out, "# TYPE http_requests_total counter"));
    EXPECT_TRUE(contains(
        out, "http_requests_total{endpoint=\"/v1/resources/{id}\",method=\"GET\",status=\"200\"} 2"))
        << out;
    EXPECT_TRUE(contains(
        out, "http_requests_total{endpoint=\"/v1/resources/{id}\",method=\"GET\",status=\"404\"} 1"));
    EXPECT_TRUE(contains(
        out, "http_requests_total{endpoint=\"/v1/resources\",method=\"POST\",status=\"201\"} 1"));
}

TEST(MetricsTest, RecordsLatencyHistogram)
{
    Metrics m("test");
    m.observe_http_request("GET", "/health", 200, 0.004);
    m.observe_http_request("GET", "/health", 200, 0.3);

    const auto out = m.serialize();
    const std::string labels = "endpoint=\"/health\",method=\"GET\",status=\"200\"";
    EXPECT_TRUE(contains(out, "# TYPE http_request_duration_seconds histogram"));
    EXPECT_TRUE(contains(out, "http_request_duration_seconds_count{" + labels + "} 2")) << out;
    EXPECT_TRUE(contains(out, "http_request_duration_seconds_bucket{" + labels + ",le=\"0.0025\"} 0"));
    EXPECT_TRUE(contains(out, "http_request_duration_seconds_bucket{" + labels + ",le=\"0.005\"} 1"));
    EXPECT_TRUE(contains(out, "http_request_duration_seconds_bucket{" + labels + ",le=\"0.5\"} 2"));
    EXPECT_TRUE(contains(out, "http_request_duration_seconds_bucket{" + labels + ",le=\"+Inf\"} 2"));
}

TEST(MetricsTest, UnmatchedRoutesShareOneLabel)
{
    Metrics m("test");
    m.observe_http_request("GET", "", 404, 0.001);
    m.observe_http_request("GET", "", 404, 0.001);

    const auto out = m.serialize();
    EXPECT_TRUE(contains(
        out, "http_requests_total{endpoint=\"unmatched\",method=\"GET\",status=\"404\"} 2"))
        << out;
}

TEST(MetricsTest, CatchAllRoutePatternsCountAsUnmatched)
{
    using corvus::metrics::endpoint_label;
    EXPECT_EQ(endpoint_label(""), "unmatched");
    EXPECT_EQ(endpoint_label("/{a}"), "unmatched");
    EXPECT_EQ(endpoint_label("/{a}/{b}/{c}"), "unmatched");
    EXPECT_EQ(endpoint_label("/health"), "/health");
    EXPECT_EQ(endpoint_label("/v1/resources/{id}"), "/v1/resources/{id}");
}

TEST(MetricsTest, UnknownMethodsCollapseToOther)
{
    EXPECT_EQ(corvus::metrics::normalize_method("GET"), "GET");
    EXPECT_EQ(corvus::metrics::normalize_method("PATCH"), "PATCH");
    EXPECT_EQ(corvus::metrics::normalize_method("BREW"), "OTHER");
    EXPECT_EQ(corvus::metrics::normalize_method(""), "OTHER");
}

TEST(MetricsTest, NegativeDurationIsClampedToZero)
{
    Metrics m("test");
    m.observe_http_request("GET", "/health", 200, -5.0);
    EXPECT_TRUE(contains(
        m.serialize(),
        "http_request_duration_seconds_sum{endpoint=\"/health\",method=\"GET\",status=\"200\"} 0"));
}

TEST(MetricsTest, RecordsResourceOperationsByOperationAndOutcome)
{
    Metrics m("test");
    m.observe_resource_operation("get", "ok", 0.002);
    m.observe_resource_operation("get", "ok", 0.004);
    m.observe_resource_operation("get", "not_found", 0.001);
    m.observe_resource_operation("create", "conflict", 0.003);

    const auto out = m.serialize();
    EXPECT_TRUE(contains(out, "# TYPE corvus_resource_operation_duration_seconds histogram"));
    EXPECT_TRUE(contains(
        out, "corvus_resource_operation_duration_seconds_count{operation=\"get\",outcome=\"ok\"} 2"))
        << out;
    EXPECT_TRUE(contains(
        out, "corvus_resource_operation_duration_seconds_count{operation=\"get\",outcome=\"not_found\"} 1"));
    EXPECT_TRUE(contains(
        out, "corvus_resource_operation_duration_seconds_count{operation=\"create\",outcome=\"conflict\"} 1"));
}

TEST(MetricsTest, CountsCacheLookupsByPrefix)
{
    Metrics m("test");
    m.record_cache_hit("resource");
    m.record_cache_hit("resource");
    m.record_cache_miss("resource");
    m.record_cache_hit("apikeys");
    m.record_cache_error("resource");

    const auto out = m.serialize();
    EXPECT_TRUE(contains(out, "cache_hits_total{prefix=\"resource\"} 2")) << out;
    EXPECT_TRUE(contains(out, "cache_misses_total{prefix=\"resource\"} 1"));
    EXPECT_TRUE(contains(out, "cache_hits_total{prefix=\"apikeys\"} 1"));
    EXPECT_TRUE(contains(out, "cache_errors_total{prefix=\"resource\"} 1"));
}

TEST(MetricsTest, RecordsPoolAcquireWaitsByOutcome)
{
    Metrics m("test");
    m.observe_db_acquire(0.00005, "ok");
    m.observe_db_acquire(5.0, "timeout");

    const auto out = m.serialize();
    EXPECT_TRUE(contains(
        out, "corvus_db_pool_acquire_duration_seconds_bucket{outcome=\"ok\",le=\"0.0001\"} 1"))
        << out;
    EXPECT_TRUE(contains(out, "corvus_db_pool_acquire_duration_seconds_count{outcome=\"timeout\"} 1"));
}

TEST(MetricsTest, ResourceCountsReplaceThePreviousSet)
{
    Metrics m("test");
    m.set_resource_counts({{"server", "active", 3}, {"db", "provisioning", 1}}, 1000);
    auto out = m.serialize();
    EXPECT_TRUE(contains(out, "corvus_managed_resources{kind=\"server\",status=\"active\"} 3")) << out;
    EXPECT_TRUE(contains(out, "corvus_managed_resources{kind=\"db\",status=\"provisioning\"} 1"));
    EXPECT_TRUE(contains(out, "corvus_managed_resources_refreshed_timestamp_seconds 1000"));

    m.set_resource_counts({{"server", "active", 3}, {"db", "active", 1}}, 1015);
    out = m.serialize();
    EXPECT_FALSE(contains(out, "status=\"provisioning\"")) << out;
    EXPECT_TRUE(contains(out, "corvus_managed_resources{kind=\"db\",status=\"active\"} 1"));
    EXPECT_TRUE(contains(out, "corvus_managed_resources_refreshed_timestamp_seconds 1015"));
}

TEST(MetricsTest, CapResourceSeriesKeepsTheLargestAndSumsTheRest)
{
    using corvus::metrics::cap_resource_series;
    using corvus::metrics::ResourceCount;

    const std::vector<ResourceCount> small{{"a", "x", 1}, {"b", "x", 2}};
    EXPECT_EQ(cap_resource_series(small, 3).size(), 2u) << "under the cap: unchanged";

    const auto capped = cap_resource_series(
        {{"a", "x", 1}, {"b", "x", 5}, {"c", "x", 3}, {"d", "x", 2}, {"e", "x", 4}}, 3);
    ASSERT_EQ(capped.size(), 3u);
    EXPECT_EQ(capped[0].kind, "b");
    EXPECT_EQ(capped[1].kind, "e");
    EXPECT_EQ(capped[2].kind, "other");
    EXPECT_EQ(capped[2].count, 1 + 3 + 2);
}

TEST(MetricsTest, CapResourceSeriesMergesIntoARealOtherEntry)
{
    const auto capped = corvus::metrics::cap_resource_series(
        {{"other", "other", 10}, {"b", "x", 5}, {"c", "x", 1}, {"d", "x", 1}}, 3);
    ASSERT_EQ(capped.size(), 2u);
    EXPECT_EQ(capped[0].kind, "other");
    EXPECT_EQ(capped[0].count, 10 + 1 + 1);
}

TEST(MetricsTest, ResourceSeriesAreCapped)
{
    Metrics m("test");
    std::vector<corvus::metrics::ResourceCount> many;
    for (int i = 0; i < 500; ++i)
        many.push_back({"kind-" + std::to_string(i), "s", 1});
    m.set_resource_counts(many, 0);

    const auto out = m.serialize();
    std::size_t series = 0;
    for (std::size_t pos = 0; (pos = out.find("corvus_managed_resources{", pos)) != std::string::npos; ++pos)
        ++series;
    EXPECT_EQ(series, corvus::metrics::kMaxResourceSeries);
}

TEST(MetricsTest, SampledMetricsAreReadAtScrapeTime)
{
    Metrics m("test");
    int depth = 3;
    m.add_sampled_gauge("test_queue_depth", "Queue depth.", [&]
                        { return std::vector<corvus::metrics::Sample>{{{}, double(depth)}}; });
    m.add_sampled_counter("test_rejected_total", "Rejections.", []
                          { return std::vector<corvus::metrics::Sample>{{{{"reason", "full"}}, 7}}; });

    auto out = m.serialize();
    EXPECT_TRUE(contains(out, "# TYPE test_queue_depth gauge")) << out;
    EXPECT_TRUE(contains(out, "test_queue_depth 3"));
    EXPECT_TRUE(contains(out, "# TYPE test_rejected_total counter"));
    EXPECT_TRUE(contains(out, "test_rejected_total{reason=\"full\"} 7"));

    depth = 9;
    EXPECT_TRUE(contains(m.serialize(), "test_queue_depth 9"));
}

TEST(MetricsTest, ThrowingSamplerIsLeftOutWithoutBreakingTheScrape)
{
    Metrics m("test");
    m.add_sampled_gauge("test_broken", "Throws.", []() -> std::vector<corvus::metrics::Sample>
                        { throw std::runtime_error("boom"); });
    m.add_sampled_gauge("test_fine", "Works.", []
                        { return std::vector<corvus::metrics::Sample>{{{}, 1}}; });

    const auto out = m.serialize();
    EXPECT_FALSE(contains(out, "test_broken"));
    EXPECT_TRUE(contains(out, "test_fine 1"));
    EXPECT_TRUE(contains(out, "corvus_build_info"));
}

TEST(MetricsTest, EventOutboxAndPublishedEvents)
{
    Metrics m("test");
    m.set_outbox_backlog(3, 12.5);
    m.record_events_published("corvus:events:resources", 2);
    m.record_events_published("corvus:events:resources", 1);

    const auto text = m.serialize();
    EXPECT_NE(text.find("corvus_event_outbox_pending 3"), std::string::npos) << text;
    EXPECT_NE(text.find("corvus_event_outbox_oldest_age_seconds 12.5"), std::string::npos);
    EXPECT_NE(text.find("corvus_events_published_total{stream=\"corvus:events:resources\"} 3"),
              std::string::npos);
}
