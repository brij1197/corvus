#include "corvus/resources/resource_events.h"

#include <utility>

namespace corvus::resources
{

    namespace
    {

        eventbus::NewEvent make_event(std::string_view type, const Resource &resource,
                                      nlohmann::json payload, const ChangeContext &context)
        {
            eventbus::NewEvent event;
            event.type = type;
            event.client_id = resource.client_id;
            event.correlation_id = context.correlation_id;
            event.actor = context.actor;
            event.payload = std::move(payload);
            return event;
        }

    } // namespace

    eventbus::NewEvent resource_created(const Resource &created, const ChangeContext &context)
    {
        return make_event(kResourceCreated, created, to_json(created), context);
    }

    eventbus::NewEvent resource_updated(const Resource &updated,
                                        const UpdateResourceRequest &request,
                                        const ChangeContext &context)
    {
        auto changed = nlohmann::json::array();
        if (request.name)
            changed.push_back("name");
        if (request.status)
            changed.push_back("status");
        if (request.metadata)
            changed.push_back("metadata");

        auto payload = to_json(updated);
        payload["changed"] = std::move(changed);
        return make_event(kResourceUpdated, updated, std::move(payload), context);
    }

    eventbus::NewEvent resource_deleted(const Resource &deleted, const ChangeContext &context)
    {
        nlohmann::json payload{
            {"id", deleted.id},
            {"kind", deleted.kind},
            {"name", deleted.name},
        };
        return make_event(kResourceDeleted, deleted, std::move(payload), context);
    }

} // namespace corvus::resources
