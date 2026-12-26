#pragma once
#include <cstdint>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace corvus::eventbus
{

    inline constexpr std::string_view kResourceStream = "corvus:events:resources";

    std::string dead_letter_stream(std::string_view stream);

    struct EventFormatError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // An event as the code making a change describes it, before it is stored.
    struct NewEvent
    {
        std::string type; // "<domain>.<past-tense verb>", e.g. "resource.created"
        int version{1};   // schema version of `payload` for this `type`
        std::string client_id;
        std::string correlation_id; // X-Request-Id of the request behind the change
        std::string actor;          // credential that made it; empty when unknown
        nlohmann::json payload = nlohmann::json::object();
    };

    struct Event : NewEvent
    {
        std::string id; // UUID; delivery is at-least-once, so deduplicate on it

        std::int64_t sequence{0};

        std::string occurred_at; // UTC, when the change's transaction started
    };

    // Field/value pairs of one stream entry, in the order XADD writes them.
    using Fields = std::vector<std::pair<std::string, std::string>>;

    Fields to_fields(const Event &event);
    Event from_fields(const Fields &fields);

} // namespace corvus::eventbus
