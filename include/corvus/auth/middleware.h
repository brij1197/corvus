#pragma once
#include "corvus/auth/authenticator.h"
#include "corvus/auth/jwt_validator.h"
#include "corvus/gateway/blocking_executor.h"
#include <drogon/drogon.h>
#include <memory>

namespace corvus::auth
{
    class ApiKeyValidator;

    /// Drogon pre-handler that authenticates every request to /v1/*
    void register_auth_middleware(std::shared_ptr<JwtValidator> jwt_validator,
                                  std::shared_ptr<ApiKeyValidator> api_key_validator,
                                  ClientCheck client_is_active,
                                  std::shared_ptr<gateway::BlockingExecutor> executor);
} // namespace corvus::auth