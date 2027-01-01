#include <gtest/gtest.h>
#include "corvus/auth/authenticator.h"

using namespace corvus::auth;

namespace
{
    const std::string kClientA = "11111111-1111-4111-8111-111111111111";
    const std::string kClientB = "22222222-2222-4222-8222-222222222222";

    const KeyCheck keys = [](const std::string &raw) -> ApiKeyInfo
    {
        if (raw == "key-a-rw")
            return {kClientA, "read,write", "key-id-a"};
        if (raw == "key-a-ro")
            return {kClientA, "read"};
        if (raw == "key-b-rw")
            return {kClientB, "read write"};
        if (raw == "key-outage")
            throw ApiKeyBackendError("redis down");
        throw ApiKeyValidationError("unknown");
    };

    const JwtCheck tokens = [](const std::string &token) -> Claims
    {
        if (token == "tok-a-rw")
            return {"user", "iss", kClientA, "read write"};
        if (token == "tok-a-ro")
            return {"user", "iss", kClientA, "read"};
        if (token == "tok-b-rw")
            return {"user", "iss", kClientB, "read write"};
        if (token == "tok-unbound")
            return {"user", "iss", std::nullopt, "read write"};
        throw JwtValidationError("bad token");
    };

    const ClientCheck all_active = [](const std::string &) { return true; };

    AuthResult run(std::string method, std::string authorization, std::string api_key,
                   const ClientCheck &client_is_active = all_active)
    {
        return authenticate({std::move(method), std::move(authorization), std::move(api_key)},
                            tokens, keys, client_is_active);
    }

    Principal ok(const AuthResult &r)
    {
        EXPECT_TRUE(std::holds_alternative<Principal>(r))
            << std::get<AuthError>(r).message;
        return std::get<Principal>(r);
    }

    AuthFailure failure(const AuthResult &r)
    {
        EXPECT_TRUE(std::holds_alternative<AuthError>(r));
        return std::get<AuthError>(r).kind;
    }
} // namespace

TEST(AuthenticatorTest, ApiKeyAloneAuthenticates)
{
    const auto p = ok(run("GET", "", "key-a-rw"));
    EXPECT_EQ(p.client_id, kClientA);
    EXPECT_TRUE(p.via_api_key);
    EXPECT_FALSE(p.via_jwt);
}

TEST(AuthenticatorTest, ClientBoundJwtAloneAuthenticates)
{
    const auto p = ok(run("GET", "Bearer tok-a-rw", ""));
    EXPECT_EQ(p.client_id, kClientA);
    EXPECT_TRUE(p.via_jwt);
}

TEST(AuthenticatorTest, NoCredentialsIs401)
{
    const auto r = run("GET", "", "");
    EXPECT_EQ(failure(r), AuthFailure::unauthorized);
    EXPECT_NE(std::get<AuthError>(r).message.find("X-Api-Key"), std::string::npos);
    EXPECT_NE(std::get<AuthError>(r).message.find("Authorization"), std::string::npos);
}

TEST(AuthenticatorTest, JwtWithoutClientIdIs401)
{
    EXPECT_EQ(failure(run("GET", "Bearer tok-unbound", "")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, JwtForDisabledClientIs401)
{
    std::string asked;
    const auto r = run("GET", "Bearer tok-a-rw", "", [&](const std::string &id)
                       { asked = id; return false; });
    EXPECT_EQ(failure(r), AuthFailure::unauthorized);
    EXPECT_EQ(asked, kClientA);
}

TEST(AuthenticatorTest, ClientStoreOutageIs503)
{
    const auto r = run("GET", "Bearer tok-a-rw", "", [](const std::string &) -> bool
                       { throw ClientBackendError("db down"); });
    EXPECT_EQ(failure(r), AuthFailure::unavailable);
}

TEST(RequiresAuthTest, MatchesV1InAnyCase)
{
    EXPECT_TRUE(requires_auth("/v1/resources"));
    EXPECT_TRUE(requires_auth("/V1/resources"));
    EXPECT_FALSE(requires_auth("/health"));
    EXPECT_FALSE(requires_auth("/v1"));
    EXPECT_FALSE(requires_auth("/v10/resources"));
}

TEST(AuthenticatorTest, InvalidJwtIs401)
{
    EXPECT_EQ(failure(run("GET", "Bearer garbage", "")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, MalformedAuthorizationHeaderIs401)
{
    EXPECT_EQ(failure(run("GET", "tok-a-rw", "")), AuthFailure::unauthorized);
    EXPECT_EQ(failure(run("GET", "Bearer ", "")), AuthFailure::unauthorized);
    EXPECT_EQ(failure(run("GET", "Basic dXNlcjpwYXNz", "")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, MatchingKeyAndJwtAuthenticate)
{
    const auto p = ok(run("POST", "Bearer tok-a-rw", "key-a-rw"));
    EXPECT_EQ(p.client_id, kClientA);
    EXPECT_TRUE(p.via_api_key && p.via_jwt);
}

TEST(AuthenticatorTest, KeyAndJwtForDifferentClientsIs401)
{
    EXPECT_EQ(failure(run("GET", "Bearer tok-b-rw", "key-a-rw")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, BadJwtNextToGoodKeyIs401)
{
    // A presented credential is never silently ignored.
    EXPECT_EQ(failure(run("GET", "Bearer garbage", "key-a-rw")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, BadKeyNextToGoodJwtIs401)
{
    EXPECT_EQ(failure(run("GET", "Bearer tok-a-rw", "nope")), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, BothCredentialsGetOnlyTheScopesBothGrant)
{
    const auto p = ok(run("GET", "Bearer tok-a-ro", "key-a-rw"));
    EXPECT_TRUE(p.has_scope("read"));
    EXPECT_FALSE(p.has_scope("write"));
    EXPECT_EQ(failure(run("DELETE", "Bearer tok-a-ro", "key-a-rw")), AuthFailure::forbidden);
}

TEST(AuthenticatorTest, KeyStoreOutageIs503)
{
    EXPECT_EQ(failure(run("GET", "", "key-outage")), AuthFailure::unavailable);
}

TEST(AuthenticatorTest, ReadScopeAllowsReads)
{
    for (const char *m : {"GET", "HEAD", "OPTIONS"})
        ok(run(m, "", "key-a-ro"));
}

TEST(AuthenticatorTest, ReadScopeCannotWrite)
{
    for (const char *m : {"POST", "PUT", "PATCH", "DELETE"})
    {
        const auto r = run(m, "", "key-a-ro");
        EXPECT_EQ(failure(r), AuthFailure::forbidden) << m;
        EXPECT_NE(std::get<AuthError>(r).message.find("write"), std::string::npos);
    }
}

TEST(AuthenticatorTest, JwtScopesAreEnforcedToo)
{
    EXPECT_EQ(failure(run("POST", "Bearer tok-a-ro", "")), AuthFailure::forbidden);
    ok(run("POST", "Bearer tok-a-rw", ""));
}

TEST(ParseScopesTest, AcceptsCommasAndSpaces)
{
    EXPECT_EQ(parse_scopes("read,write"), (std::set<std::string>{"read", "write"}));
    EXPECT_EQ(parse_scopes("read write"), (std::set<std::string>{"read", "write"}));
    EXPECT_EQ(parse_scopes(" read ,, write "), (std::set<std::string>{"read", "write"}));
    EXPECT_TRUE(parse_scopes("").empty());
}

TEST(RequiredScopeTest, MapsMethods)
{
    EXPECT_EQ(required_scope("GET"), "read");
    EXPECT_EQ(required_scope("HEAD"), "read");
    EXPECT_EQ(required_scope("POST"), "write");
    EXPECT_EQ(required_scope("PATCH"), "write");
    EXPECT_EQ(required_scope("DELETE"), "write");
}
TEST(AuthenticatorTest, JwtWithNonUuidClientIdIs401)
{
    const JwtCheck bad = [](const std::string &) -> Claims
    { return {"user", "iss", std::string("not-a-uuid"), "read write"}; };
    const auto r = authenticate({"GET", "Bearer t", ""}, bad, keys, all_active);
    EXPECT_EQ(failure(r), AuthFailure::unauthorized);
}

TEST(AuthenticatorTest, JwtClientIdIsNormalizedToLowercase)
{
    const JwtCheck upper = [](const std::string &) -> Claims
    { return {"user", "iss", std::string("AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA"), "read"}; };
    const auto p = ok(authenticate({"GET", "Bearer t", ""}, upper, keys, all_active));
    EXPECT_EQ(p.client_id, "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
}

TEST(AuthenticatorTest, KeyAndJwtMatchRegardlessOfUuidCase)
{
    const JwtCheck upper = [](const std::string &) -> Claims
    { return {"user", "iss", std::string("AAAAAAAA-1111-4111-8111-111111111111"), "read write"}; };
    const KeyCheck key = [](const std::string &) -> ApiKeyInfo
    { return {"aaaaaaaa-1111-4111-8111-111111111111", "read"}; };
    const auto p = ok(authenticate({"GET", "Bearer t", "k"}, upper, key, all_active));
    EXPECT_EQ(p.client_id, "aaaaaaaa-1111-4111-8111-111111111111");
}

TEST(IsUuidTest, AcceptsOnlyTheCanonicalForm)
{
    EXPECT_TRUE(is_uuid("3f2b8c1e-9a4d-4e6f-8b2a-1c3d5e7f9a0b"));
    EXPECT_TRUE(is_uuid("3F2B8C1E-9A4D-4E6F-8B2A-1C3D5E7F9A0B"));
    EXPECT_FALSE(is_uuid(""));
    EXPECT_FALSE(is_uuid("not-a-uuid"));
    EXPECT_FALSE(is_uuid("3f2b8c1e9a4d4e6f8b2a1c3d5e7f9a0b"));
    EXPECT_FALSE(is_uuid("3f2b8c1e-9a4d-4e6f-8b2a-1c3d5e7f9a0b' OR '1'='1"));
    EXPECT_FALSE(is_uuid("zf2b8c1e-9a4d-4e6f-8b2a-1c3d5e7f9a0b"));
}

TEST(AuthenticatorTest, ActorNamesTheCredential)
{
    EXPECT_EQ(ok(run("GET", "", "key-a-rw")).actor, "apikey:key-id-a");
    EXPECT_EQ(ok(run("GET", "Bearer tok-a-rw", "")).actor, "jwt:user");
    EXPECT_EQ(ok(run("GET", "Bearer tok-a-rw", "key-a-rw")).actor, "jwt:user");
}

TEST(AuthenticatorTest, TokenWithoutSubjectFallsBackToTheKey)
{
    const JwtCheck anonymous = [](const std::string &) -> Claims
    { return {"", "iss", kClientA, "read"}; };
    EXPECT_EQ(ok(authenticate({"GET", "Bearer t", "key-a-rw"}, anonymous, keys, all_active)).actor,
              "apikey:key-id-a");
    EXPECT_EQ(ok(authenticate({"GET", "Bearer t", ""}, anonymous, keys, all_active)).actor, "");
}
