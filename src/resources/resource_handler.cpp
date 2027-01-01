#include "corvus/resources/resource_handler.h"
#include "corvus/auth/client_context.h"
#include "corvus/api/response.h"
#include "corvus/api/request_id.h"
#include <nlohmann/json.hpp>
#include <cctype>
#include <sstream>

namespace corvus::resources
{
    namespace
    {
        Json::Value to_json_value(const nlohmann::json &j)
        {
            Json::Value out;
            Json::CharReaderBuilder builder;
            std::string errors;
            std::istringstream stream(j.dump());

            if (!Json::parseFromStream(builder, stream, &out, &errors))
                throw std::runtime_error("Failed to convert resource JSON: " + errors);
            return out;
        }

        bool is_uuid(const std::string &value)
        {
            if (value.size() != 36)
                return false;

            for (std::size_t i = 0; i < value.size(); ++i)
            {
                const char c = value[i];
                if (i == 8 || i == 13 || i == 18 || i == 23)
                {
                    if (c != '-')
                        return false;
                }
                else if (!std::isxdigit(static_cast<unsigned char>(c)))
                {
                    return false;
                }
            }
            return true;
        }

    } // namespace

    ResourceHandler create_resource_handler(std::shared_ptr<ResourceService> service)
    {
        return [service](const drogon::HttpRequestPtr &req, HandlerCallback &&callback)
        {
            const auto request_id = corvus::api::get_request_id(req);
            const auto client_id = corvus::auth::get_client_id(req);

            if (client_id.empty())
            {
                LOG_ERROR << "client_id missing on authenticated route "
                          << "(request_id =" << request_id << ")";
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
                return;
            }

            nlohmann::json body;
            try
            {
                body = nlohmann::json::parse(req->getBody());
            }
            catch (const nlohmann::json::exception &e)
            {
                LOG_DEBUG << "Malformed JSON body (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::bad_request,
                    "Request body is not valid JSON.",
                    request_id));
                return;
            }

            try
            {
                const auto create_request = parse_create_request(body);
                const auto created = service->create(
                    client_id, create_request, {request_id, corvus::auth::get_actor(req)});

                auto response = corvus::api::respond_created(
                    to_json_value(to_json(created)), request_id);
                response->addHeader("Location", "/v1/resources/" + created.id);
                callback(response);
            }
            catch (const ResourceValidationError &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::unprocessable_entity,
                    e.what(),
                    request_id));
            }
            catch (const ResourceAlreadyExists &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_already_exists,
                    e.what(),
                    request_id));
            }
            catch (const std::exception &e)
            {
                LOG_ERROR << "create resource failed (request_id="
                          << request_id << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
            }
        };
    }

    ResourceIdHandler get_resource_handler(std::shared_ptr<ResourceService> service)
    {
        return [service](const drogon::HttpRequestPtr &req,
                         HandlerCallback &&callback,
                         const std::string &id)
        {
            const auto request_id = corvus::api::get_request_id(req);
            const auto client_id = corvus::auth::get_client_id(req);

            if (client_id.empty())
            {
                LOG_ERROR << "client_id missing on authenticated route "
                          << "(request_id=" << request_id << ")";
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
                return;
            }

            if (!is_uuid(id))
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    "Resource not found: " + id,
                    request_id));
                return;
            }

            try
            {
                const auto resource = service->get(client_id, id);
                callback(corvus::api::respond_ok(
                    to_json_value(to_json(resource)), request_id));
            }
            catch (const ResourceNotFound &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    e.what(),
                    request_id));
            }
            catch (const std::exception &e)
            {
                LOG_ERROR << "get resource failed (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
            }
        };
    }
    std::optional<int> parse_limit_param(const std::string &raw)
    {
        try
        {
            std::size_t consumed = 0;
            const int parsed = std::stoi(raw, &consumed);
            if (consumed != raw.size())
                return std::nullopt;
            return parsed;
        }
        catch (const std::exception &)
        {
            return std::nullopt;
        }
    }

    ResourceHandler list_resources_handler(std::shared_ptr<ResourceService> service)
    {
        return [service](const drogon::HttpRequestPtr &req,
                         HandlerCallback &&callback)
        {
            const auto request_id = corvus::api::get_request_id(req);
            const auto client_id = corvus::auth::get_client_id(req);

            if (client_id.empty())
            {
                LOG_ERROR << "client_id missing on authenticated route "
                          << "(request_id=" << request_id << ")";
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
                return;
            }

            ListFilter filter;

            const auto kind = req->getParameter("kind");
            if (!kind.empty())
                filter.kind = kind;

            const auto status = req->getParameter("status");
            if (!status.empty())
                filter.status = status;

            const auto cursor = req->getParameter("cursor");
            if (!cursor.empty())
                filter.cursor = cursor;

            const auto limit = req->getParameter("limit");
            if (!limit.empty())
            {
                const auto parsed = parse_limit_param(limit);
                if (!parsed)
                {
                    callback(corvus::api::respond_error(
                        corvus::api::ErrorCode::bad_request,
                        "Query parameter 'limit' must be an integer.",
                        request_id));
                    return;
                }
                filter.limit = *parsed;
            }

            try
            {
                const auto result = service->list(client_id, filter);

                Json::Value items(Json::arrayValue);
                for (const auto &resource : result.items)
                    items.append(to_json_value(to_json(resource)));

                callback(corvus::api::respond_list(
                    items, request_id, result.next_cursor, result.has_more));
            }
            catch (const InvalidCursorError &)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::bad_request,
                    "Query parameter 'cursor' is not valid.",
                    request_id));
            }
            catch (const std::exception &e)
            {
                LOG_ERROR << "list resources failed (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
            }
        };
    }
    ResourceIdHandler update_resource_handler(std::shared_ptr<ResourceService> service)
    {
        return [service](const drogon::HttpRequestPtr &req,
                         HandlerCallback &&callback,
                         const std::string &id)
        {
            const auto request_id = corvus::api::get_request_id(req);
            const auto client_id = corvus::auth::get_client_id(req);

            if (client_id.empty())
            {
                LOG_ERROR << "client_id missing on authenticated route "
                          << "(request_id=" << request_id << ")";
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
                return;
            }

            if (!is_uuid(id))
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    "Resource not found: " + id,
                    request_id));
                return;
            }

            nlohmann::json body;
            try
            {
                body = nlohmann::json::parse(req->getBody());
            }
            catch (const nlohmann::json::exception &e)
            {
                LOG_DEBUG << "Malformed JSON body (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::bad_request,
                    "Request body is not valid JSON.",
                    request_id));
                return;
            }

            try
            {
                const auto update_request = parse_update_request(body);
                const auto updated = service->update(
                    client_id, id, update_request, {request_id, corvus::auth::get_actor(req)});

                callback(corvus::api::respond_ok(
                    to_json_value(to_json(updated)), request_id));
            }
            catch (const ResourceValidationError &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::unprocessable_entity,
                    e.what(),
                    request_id));
            }
            catch (const ResourceNotFound &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    e.what(),
                    request_id));
            }
            catch (const ResourceAlreadyExists &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_already_exists,
                    e.what(),
                    request_id));
            }
            catch (const std::exception &e)
            {
                LOG_ERROR << "update resource failed (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
            }
        };
    }
    ResourceIdHandler delete_resource_handler(std::shared_ptr<ResourceService> service)
    {
        return [service](const drogon::HttpRequestPtr &req,
                         HandlerCallback &&callback,
                         const std::string &id)
        {
            const auto request_id = corvus::api::get_request_id(req);
            const auto client_id = corvus::auth::get_client_id(req);

            if (client_id.empty())
            {
                LOG_ERROR << "client_id missing on authenticated route "
                          << "(request_id=" << request_id << ")";
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
                return;
            }

            if (!is_uuid(id))
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    "Resource not found: " + id,
                    request_id));
                return;
            }

            try
            {
                service->remove(client_id, id, {request_id, corvus::auth::get_actor(req)});
                callback(corvus::api::respond_ok(Json::Value(), request_id));
            }
            catch (const ResourceNotFound &e)
            {
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::resource_not_found,
                    e.what(),
                    request_id));
            }
            catch (const std::exception &e)
            {
                LOG_ERROR << "delete resource failed (request_id=" << request_id
                          << "): " << e.what();
                callback(corvus::api::respond_error(
                    corvus::api::ErrorCode::internal_error,
                    "An unexpected error occurred.",
                    request_id));
            }
        };
    }
} // namespace corvus::resources