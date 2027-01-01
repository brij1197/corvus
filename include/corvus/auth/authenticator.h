#pragma once
#include "corvus/auth/api_key_validator.h"
#include "corvus/auth/jwt_validator.h"
#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace corvus::auth
{
    struct Principal
    {
        std::string client_id;
        std::set<std::string> scopes;
        bool via_api_key{false};
        bool via_jwt{false};

        // Who is acting: "jwt:<subject>" when a token names one, otherwise
        // "apikey:<key id>". Empty when neither is known.
        std::string actor{};

        bool has_scope(const std::string &scope) const { return scopes.count(scope) > 0; }
    };

    enum class AuthFailure
    {
        unauthorized, // 401: no credential, or a bad one
        forbidden,    // 403: authenticated, but missing the scope
        unavailable,  // 503: the key store couldn't be consulted
    };

    struct AuthError
    {
        AuthFailure kind;
        std::string message;
    };

    using AuthResult = std::variant<Principal, AuthError>;

    struct Credentials
    {
        std::string method;
        std::string authorization;
        std::string api_key;
    };

    using JwtCheck = std::function<Claims(const std::string &token)>;
    using KeyCheck = std::function<ApiKeyInfo(const std::string &raw_key)>;

    // The client store couldn't be consulted.
    struct ClientBackendError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // True if the client exists and is active. Throws ClientBackendError.
    using ClientCheck = std::function<bool(const std::string &client_id)>;

    std::set<std::string> parse_scopes(std::string_view raw);

    bool is_uuid(std::string_view value);

    std::string required_scope(std::string_view method);

    // Ignores case because Drogon does when it matches routes.
    bool requires_auth(std::string_view path);

    AuthResult authenticate(const Credentials &creds,
                            const JwtCheck &check_jwt,
                            const KeyCheck &check_key,
                            const ClientCheck &client_is_active);

} // namespace corvus::auth