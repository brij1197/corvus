#include "corvus/resources/resource_events.h"
#include <gtest/gtest.h>

using namespace corvus::resources;

namespace
{

    const ChangeContext kContext{"req-6f2a", "apikey:3f9c"};

    Resource sample_resource()
    {
        Resource r;
        r.id = "11111111-1111-4111-8111-111111111111";
        r.client_id = "22222222-2222-4222-8222-222222222222";
        r.kind = "server";
        r.name = "web-01";
        r.status = "active";
        r.metadata = {{"rack", 7}};
        r.created_at = "2026-12-21T09:00:00.000000Z";
        r.updated_at = "2026-12-21T09:30:12.345678Z";
        return r;
    }

    void expect_envelope(const corvus::eventbus::NewEvent &event, const std::string &type)
    {
        EXPECT_EQ(event.type, type);
        EXPECT_EQ(event.version, 1);
        EXPECT_EQ(event.client_id, sample_resource().client_id);
        EXPECT_EQ(event.correlation_id, "req-6f2a");
        EXPECT_EQ(event.actor, "apikey:3f9c");
    }

} // namespace

TEST(ResourceEventsTest, CreatedCarriesTheResourceAsTheApiReturnsIt)
{
    const auto event = resource_created(sample_resource(), kContext);
    expect_envelope(event, "resource.created");
    EXPECT_EQ(event.payload, to_json(sample_resource()));
}

TEST(ResourceEventsTest, UpdatedAddsTheFieldsTheRequestSet)
{
    UpdateResourceRequest request;
    request.status = "active";
    request.metadata = nlohmann::json{{"rack", 7}};

    const auto event = resource_updated(sample_resource(), request, kContext);
    expect_envelope(event, "resource.updated");

    auto expected = to_json(sample_resource());
    expected["changed"] = {"status", "metadata"};
    EXPECT_EQ(event.payload, expected);
}

TEST(ResourceEventsTest, UpdatedListsASingleFieldAsAnArray)
{
    UpdateResourceRequest request;
    request.name = "web-01";
    const auto event = resource_updated(sample_resource(), request, kContext);
    EXPECT_EQ(event.payload.at("changed"), nlohmann::json::array({"name"}));
}

TEST(ResourceEventsTest, DeletedIdentifiesTheResourceOnly)
{
    const auto event = resource_deleted(sample_resource(), kContext);
    expect_envelope(event, "resource.deleted");
    EXPECT_EQ(event.payload, (nlohmann::json{{"id", sample_resource().id},
                                             {"kind", "server"},
                                             {"name", "web-01"}}));
}
