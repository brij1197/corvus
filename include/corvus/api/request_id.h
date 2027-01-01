#pragma once
#include <drogon/drogon.h>
#include <string>
#include <string_view>

namespace corvus::api
{

    /// Key used to store the request ID in drogon request attributes
    inline constexpr const char *kRequestIdKey = "corvus-request-id";

    /// Whether a client-supplied request ID is safe to log and store:
    /// 1 to 128 printable ASCII characters, no spaces.
    bool is_valid_request_id(std::string_view id);

    /// The request's ID: the one already assigned, else a valid X-Request-ID
    /// header, else a new UUID.
    std::string get_request_id(const drogon::HttpRequestPtr &req);

    /// Generate a new UUID v4 string
    std::string generate_uuid();

} // namespace corvus::api