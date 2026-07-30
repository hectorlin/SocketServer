#pragma once

#include <string_view>

namespace core {

class IService {
public:
    virtual ~IService() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    virtual bool init() = 0;
    virtual void shutdown() = 0;
    [[nodiscard]] virtual bool is_running() const noexcept = 0;
};

}  // namespace core
