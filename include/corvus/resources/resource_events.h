#pragma once
#include "corvus/eventbus/event.h"
#include "corvus/resources/resource.h"
#include <string>
#include <string_view>

namespace corvus::resources
{

    inline constexpr std::string_view kResourceCreated = "resource.created";
    inline constexpr std::string_view kResourceUpdated = "resource.updated";
    inline constexpr std::string_view kResourceDeleted = "resource.deleted";

    // Who caused the change, and in which request.
    struct ChangeContext
    {
        std::string correlation_id;
        std::string actor; // empty when unknown
    };

    eventbus::NewEvent resource_created(const Resource &created, const ChangeContext &context);

    // Payload: the resource after the update, plus `changed`: the fields the
    // request set, whether or not their values differ from before.
    eventbus::NewEvent resource_updated(const Resource &updated,
                                        const UpdateResourceRequest &request,
                                        const ChangeContext &context);

    eventbus::NewEvent resource_deleted(const Resource &deleted, const ChangeContext &context);

} // namespace corvus::resources
