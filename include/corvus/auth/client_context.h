#pragma once
#include <drogon/drogon.h>
#include <string>

namespace corvus::auth
{
    inline constexpr const char *kClientIdKey = "corvus-client-id";
    inline constexpr const char *kActorKey = "corvus-actor";

    std::string get_client_id(const drogon::HttpRequestPtr &req);

    // See Principal::actor.
    std::string get_actor(const drogon::HttpRequestPtr &req);

} // namespace corvus::auth