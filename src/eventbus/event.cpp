#include "corvus/eventbus/event.h"

#include <algorithm>
#include <charconv>

namespace corvus::eventbus
{

    namespace
    {

        void validate(const Event &event)
        {
            const auto require = [](std::string_view field, const std::string &value)
            {
                if (value.empty())
                    throw EventFormatError("event field '" + std::string(field) + "' is missing or empty");
            };

            require("id", event.id);
            require("type", event.type);
            require("occurred_at", event.occurred_at);
            require("client_id", event.client_id);
            require("correlation_id", event.correlation_id);

            if (event.sequence < 1)
                throw EventFormatError("event field 'sequence' must be positive");
            if (event.version < 1)
                throw EventFormatError("event field 'version' must be positive");
            if (!event.payload.is_object())
                throw EventFormatError("event field 'payload' must be a JSON object");
        }

        // Empty when absent; validate() rejects that for required fields.
        std::string find(const Fields &fields, std::string_view name)
        {
            const auto it = std::find_if(fields.begin(), fields.end(),
                                         [&](const auto &field)
                                         { return field.first == name; });
            return it == fields.end() ? std::string{} : it->second;
        }

        template <typename Int>
        Int find_integer(const Fields &fields, std::string_view name)
        {
            const auto text = find(fields, name);
            Int value{};
            const auto *end = text.data() + text.size();
            const auto [parsed_to, error] = std::from_chars(text.data(), end, value);
            if (error != std::errc{} || parsed_to != end)
                throw EventFormatError("event field '" + std::string(name) + "' is not a valid integer");
            return value;
        }

    } // namespace

    std::string dead_letter_stream(std::string_view stream)
    {
        return std::string(stream) + ":dlq";
    }

    Fields to_fields(const Event &event)
    {
        validate(event);
        return {
            {"id", event.id},
            {"sequence", std::to_string(event.sequence)},
            {"type", event.type},
            {"version", std::to_string(event.version)},
            {"occurred_at", event.occurred_at},
            {"client_id", event.client_id},
            {"correlation_id", event.correlation_id},
            {"actor", event.actor},
            {"payload", event.payload.dump()},
        };
    }

    Event from_fields(const Fields &fields)
    {
        Event event;
        event.id = find(fields, "id");
        event.sequence = find_integer<std::int64_t>(fields, "sequence");
        event.type = find(fields, "type");
        event.version = find_integer<int>(fields, "version");
        event.occurred_at = find(fields, "occurred_at");
        event.client_id = find(fields, "client_id");
        event.correlation_id = find(fields, "correlation_id");
        event.actor = find(fields, "actor");
        event.payload = nlohmann::json::parse(find(fields, "payload"), nullptr, /*allow_exceptions=*/false);
        validate(event);
        return event;
    }

} // namespace corvus::eventbus
