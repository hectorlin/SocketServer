#pragma once

#include <string_view>

namespace core {

/// Lifecycle contract for all application services.
class IService {
public:
    virtual ~IService() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    /// Prepare resources. Return false on fatal failure.
    virtual bool init() = 0;

    /// Tear down resources; safe to call more than once.
    virtual void shutdown() = 0;

    [[nodiscard]] virtual bool is_running() const noexcept = 0;
};

}  // namespace core
