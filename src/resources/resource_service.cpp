#include "corvus/resources/resource_service.h"
#include <algorithm>
#include <cctype>
#include <drogon/drogon.h>
#include <chrono>
#include <exception>
#include <type_traits>
#include <pqxx/pqxx>

namespace corvus::resources
{

    ResourceService::ResourceService(std::shared_ptr<ResourceRepository> repository, std::shared_ptr<db::CacheAside> cache)
        : repository_(std::move(repository)), cache_(std::move(cache))
    {
    }

    std::string ResourceService::cache_key(const std::string &client_id, const std::string &id) const
    {
        std::string key = "resource:" + client_id + ":" + id;
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c)
                       { return static_cast<char>(std::tolower(c)); });
        return key;
    }

    namespace
    {
        std::string_view outcome_of(std::exception_ptr e)
        {
            try
            {
                std::rethrow_exception(e);
            }
            catch (const ResourceNotFound &)
            {
                return "not_found";
            }
            catch (const ResourceAlreadyExists &)
            {
                return "conflict";
            }
            catch (const InvalidCursorError &)
            {
                return "invalid";
            }
            catch (...)
            {
                return "error";
            }
        }
    } // namespace

    template <typename Fn>
    auto ResourceService::observed(std::string_view operation, Fn &&fn) -> decltype(fn())
    {
        if (!observer_)
            return fn();

        const auto start = std::chrono::steady_clock::now();
        auto report = [&](std::string_view outcome)
        {
            observer_(operation, outcome,
                      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        };
        try
        {
            if constexpr (std::is_void_v<decltype(fn())>)
            {
                fn();
                report("ok");
            }
            else
            {
                auto result = fn();
                report("ok");
                return result;
            }
        }
        catch (...)
        {
            report(outcome_of(std::current_exception()));
            throw;
        }
    }

    Resource ResourceService::create(const std::string &client_id, const CreateResourceRequest &req,
                                     const ChangeContext &context)
    {
        return observed("create", [&]() -> Resource
        {
            try
            {
                return repository_->create(client_id, req, context);
            }
            catch (const pqxx::unique_violation &)
            {
                throw ResourceAlreadyExists("A resource named '" + req.name + "' already exists");
            }
        });
    }

    Resource ResourceService::get(const std::string &client_id, const std::string &id)
    {
        return observed("get", [&]() -> Resource
        {
            const auto key = cache_key(client_id, id);
            if (const auto cached = cache_->get(key))
                return from_json(nlohmann::json::parse(*cached));

            // Taken before the read so a write that lands during it is detected.
            const auto version = cache_->version(key);

            const auto found = repository_->find_by_id(client_id, id);
            if (!found)
                throw ResourceNotFound("Resource not found: " + id);

            if (version)
                cache_->put_if_version(key, *version, to_json(*found).dump(),
                                       kResourceCacheTtlSeconds);
            return *found;
        });
    }

    ListResult ResourceService::list(const std::string &client_id, const ListFilter &filter)
    {
        return observed("list", [&]() -> ListResult
        {
            return repository_->list(client_id, filter);
        });
    }

    Resource ResourceService::update(const std::string &client_id, const std::string &id,
                                     const UpdateResourceRequest &req, const ChangeContext &context)
    {
        return observed("update", [&]() -> Resource
        {
            std::optional<Resource> updated;
            try
            {
                updated = repository_->update(client_id, id, req, context);
            }
            catch (const pqxx::unique_violation &)
            {
                throw ResourceAlreadyExists(req.name ? "A resource named '" + *req.name + "' already exists" : "Update would violate a uniqueness constraint");
            }

            if (!updated)
                throw ResourceNotFound("Resource not found: " + id);

            const auto key = cache_key(client_id, id);
            if (!cache_->invalidate_versioned(key))
            {
                LOG_WARN << "update committed for " << id
                         << " but cache eviction failed; stale until TTL";
            }
            return *updated;
        });
    }

    void ResourceService::remove(const std::string &client_id, const std::string &id,
                                 const ChangeContext &context)
    {
        return observed("delete", [&]() -> void
        {
            const bool deleted = repository_->remove(client_id, id, context);
            if (!deleted)
                throw ResourceNotFound("Resource not found: " + id);

            const auto key = cache_key(client_id, id);
            if (!cache_->invalidate_versioned(key))
            {
                LOG_WARN << "delete committed for " << id
                         << " but cache eviction failed; stale until TTL";
            }
        });
    }
} // namespace corvus::resources