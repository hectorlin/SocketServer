#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <concepts>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace core {

template <typename T>
concept ServiceType = std::derived_from<T, IService> && SingletonLike<T>;

/// Central registry that owns the start/stop order of singleton services.
class ServiceLocator final : public Singleton<ServiceLocator> {
    friend class Singleton<ServiceLocator>;

public:
    template <ServiceType T>
    void register_service() {
        std::scoped_lock lock(mutex_);
        auto* svc = &T::instance();
        const std::string key{svc->name()};
        if (registry_.contains(key)) {
            return;
        }
        registry_.emplace(key, svc);
        order_.push_back(svc);
    }

    template <ServiceType T>
    [[nodiscard]] T& get() {
        return T::instance();
    }

    [[nodiscard]] IService* find(std::string_view name) {
        std::scoped_lock lock(mutex_);
        auto it = registry_.find(std::string{name});
        return it == registry_.end() ? nullptr : it->second;
    }

    /// Init services in registration order.
    bool init_all() {
        std::scoped_lock lock(mutex_);
        for (auto* svc : order_) {
            if (!svc->init()) {
                return false;
            }
        }
        return true;
    }

    /// Shutdown in reverse registration order.
    void shutdown_all() {
        std::scoped_lock lock(mutex_);
        for (auto it = order_.rbegin(); it != order_.rend(); ++it) {
            (*it)->shutdown();
        }
    }

private:
    ServiceLocator() = default;

    std::mutex mutex_;
    std::unordered_map<std::string, IService*> registry_;
    std::vector<IService*> order_;
};

}  // namespace core
