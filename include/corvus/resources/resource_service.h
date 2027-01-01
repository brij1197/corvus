#pragma once
#include "corvus/db/cache_aside.h"
#include "corvus/resources/resource.h"
#include "corvus/resources/resource_repository.h"
#include <functional>
#include <memory>
#include <string_view>
#include <stdexcept>
#include <string>

namespace corvus::resources
{
    struct ResourceNotFound : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    struct ResourceAlreadyExists : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    constexpr int kResourceCacheTtlSeconds = 60;

    class ResourceService
    {
    public:
        ResourceService(std::shared_ptr<ResourceRepository> repository, std::shared_ptr<db::CacheAside> cache);

        Resource create(const std::string &client_id, const CreateResourceRequest &req,
                        const ChangeContext &context);

        Resource get(const std::string &client_id, const std::string &id);

        ListResult list(const std::string &client_id, const ListFilter &filter);

        Resource update(const std::string &client_id, const std::string &id,
                        const UpdateResourceRequest &req, const ChangeContext &context);

        void remove(const std::string &client_id, const std::string &id, const ChangeContext &context);

        using OperationObserver =
            std::function<void(std::string_view operation, std::string_view outcome, double seconds)>;
        void set_operation_observer(OperationObserver observer) { observer_ = std::move(observer); }

    private:
        template <typename Fn>
        auto observed(std::string_view operation, Fn &&fn) -> decltype(fn());

        std::string cache_key(const std::string &client_id, const std::string &id) const;

        std::shared_ptr<ResourceRepository> repository_;
        std::shared_ptr<db::CacheAside> cache_;
        OperationObserver observer_;
    };
} // namespace corvus::resources