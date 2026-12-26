#include "corvus/eventbus/event.h"
#include <algorithm>
#include <gtest/gtest.h>

using namespace corvus::eventbus;

namespace
{

    Event sample_event()
    {
        Event e;
        e.id = "0193f2c4-7a10-4c1e-9d55-1f6c2b3a4d5e";
        e.sequence = 42;
        e.type = "resource.updated";
        e.version = 1;
        e.occurred_at = "2026-12-21T09:30:12.345678Z";
        e.client_id = "7c1e0f52-93c4-4a57-8a1b-0d9e8f7a6b5c";
        e.correlation_id = "req-6f2a";
        e.actor = "apikey:3f9c";
        e.payload = {{"id", "r-1"}, {"metadata", {{"rack", 7}}}};
        return e;
    }

    Fields with(Fields fields, const std::string &name, const std::string &value)
    {
        for (auto &[key, current] : fields)
            if (key == name)
                current = value;
        return fields;
    }

    Fields without(Fields fields, const std::string &name)
    {
        std::erase_if(fields, [&](const auto &field)
                      { return field.first == name; });
        return fields;
    }

} // namespace

TEST(EventTest, SurvivesARoundTripThroughStreamFields)
{
    const auto original = sample_event();
    const auto copy = from_fields(to_fields(original));

    EXPECT_EQ(copy.id, original.id);
    EXPECT_EQ(copy.sequence, original.sequence);
    EXPECT_EQ(copy.type, original.type);
    EXPECT_EQ(copy.version, original.version);
    EXPECT_EQ(copy.occurred_at, original.occurred_at);
    EXPECT_EQ(copy.client_id, original.client_id);
    EXPECT_EQ(copy.correlation_id, original.correlation_id);
    EXPECT_EQ(copy.actor, original.actor);
    EXPECT_EQ(copy.payload, original.payload);
}

// The names are a contract with every consumer. Changing one breaks events
// already in the stream.
TEST(EventTest, FieldNamesAreStable)
{
    std::vector<std::string> names;
    for (const auto &[name, value] : to_fields(sample_event()))
        names.push_back(name);

    EXPECT_EQ(names, (std::vector<std::string>{"id", "sequence", "type", "version", "occurred_at",
                                               "client_id", "correlation_id", "actor", "payload"}));
}

TEST(EventTest, KeepsUnicodeAndQuotesInThePayload)
{
    auto event = sample_event();
    event.payload = {{"name", "caf\xc3\xa9 \"one\"\nline two"}};
    EXPECT_EQ(from_fields(to_fields(event)).payload, event.payload);
}

TEST(EventTest, KeepsSequencesBeyond32Bits)
{
    auto event = sample_event();
    event.sequence = 9'000'000'000;
    EXPECT_EQ(from_fields(to_fields(event)).sequence, 9'000'000'000);
}

TEST(EventTest, IgnoresFieldsItDoesNotKnow)
{
    auto fields = to_fields(sample_event());
    fields.emplace_back("error", "handler failed");
    EXPECT_EQ(from_fields(fields).id, sample_event().id);
}

TEST(EventTest, ActorIsOptional)
{
    auto event = sample_event();
    event.actor.clear();
    EXPECT_EQ(from_fields(to_fields(event)).actor, "");
    EXPECT_EQ(from_fields(without(to_fields(event), "actor")).actor, "");
}

TEST(EventTest, RejectsMissingRequiredFields)
{
    for (const std::string name : {"id", "sequence", "type", "version", "occurred_at",
                                   "client_id", "correlation_id", "payload"})
    {
        SCOPED_TRACE(name);
        EXPECT_THROW(from_fields(without(to_fields(sample_event()), name)), EventFormatError);
    }
}

TEST(EventTest, ErrorsNameTheField)
{
    try
    {
        from_fields(without(to_fields(sample_event()), "client_id"));
        FAIL() << "expected EventFormatError";
    }
    catch (const EventFormatError &e)
    {
        EXPECT_NE(std::string(e.what()).find("client_id"), std::string::npos) << e.what();
    }
}

TEST(EventTest, RejectsMalformedNumbers)
{
    for (const std::string name : {"sequence", "version"})
        for (const std::string value : {"", "abc", "1x", " 1", "1.5", "0", "-1", "99999999999999999999"})
        {
            SCOPED_TRACE(name + "='" + value + "'");
            EXPECT_THROW(from_fields(with(to_fields(sample_event()), name, value)), EventFormatError);
        }
}

TEST(EventTest, RejectsPayloadsThatAreNotJsonObjects)
{
    for (const std::string payload : {"", "{", "[1,2]", "\"text\"", "null"})
    {
        SCOPED_TRACE(payload);
        EXPECT_THROW(from_fields(with(to_fields(sample_event()), "payload", payload)), EventFormatError);
    }
}

TEST(EventTest, RefusesToEncodeAnInvalidEvent)
{
    auto no_id = sample_event();
    no_id.id.clear();
    EXPECT_THROW(to_fields(no_id), EventFormatError);

    auto no_sequence = sample_event();
    no_sequence.sequence = 0;
    EXPECT_THROW(to_fields(no_sequence), EventFormatError);

    auto bad_payload = sample_event();
    bad_payload.payload = nlohmann::json::array();
    EXPECT_THROW(to_fields(bad_payload), EventFormatError);
}

TEST(EventTest, StreamNames)
{
    EXPECT_EQ(kResourceStream, "corvus:events:resources");
    EXPECT_EQ(dead_letter_stream(kResourceStream), "corvus:events:resources:dlq");
}
