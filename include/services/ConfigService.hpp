#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace services {

struct ServerConfig {
    std::string host{"0.0.0.0"};
    std::uint16_t port{8080};
    int backlog{128};
    std::size_t max_clients{1024};
    std::size_t recv_buffer_size{4096};
};

class ConfigService final : public core::IService,
                            public core::Singleton<ConfigService> {
    friend class core::Singleton<ConfigService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "ConfigService";
    }

    bool init() override {
        // Defaults; override via apply_cli / set.
        running_ = true;
        return true;
    }

    void shutdown() override { running_ = false; }

    [[nodiscard]] bool is_running() const noexcept override { return running_; }

    [[nodiscard]] const ServerConfig& server() const noexcept { return server_; }

    void set_host(std::string host) { server_.host = std::move(host); }
    void set_port(std::uint16_t port) noexcept { server_.port = port; }
    void set_backlog(int backlog) noexcept { server_.backlog = backlog; }
    void set_max_clients(std::size_t n) noexcept { server_.max_clients = n; }

    void set_option(std::string key, std::string value) {
        options_[std::move(key)] = std::move(value);
    }

    [[nodiscard]] std::string_view get_option(std::string_view key,
                                              std::string_view fallback = {}) const {
        auto it = options_.find(std::string{key});
        return it == options_.end() ? fallback : it->second;
    }

    /// Apply common CLI flags: --host, --port, --backlog.
    void apply_cli(int argc, char* argv[]) {
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg{argv[i]};
            auto next = [&]() -> std::string_view {
                if (i + 1 >= argc) {
                    return {};
                }
                return argv[++i];
            };

            if (arg == "--host") {
                set_host(std::string{next()});
            } else if (arg == "--port") {
                set_port(static_cast<std::uint16_t>(std::stoi(std::string{next()})));
            } else if (arg == "--backlog") {
                set_backlog(std::stoi(std::string{next()}));
            } else if (arg == "--max-clients") {
                set_max_clients(static_cast<std::size_t>(std::stoul(std::string{next()})));
            }
        }
    }

private:
    ConfigService() = default;

    ServerConfig server_{};
    std::unordered_map<std::string, std::string> options_;
    bool running_{false};
};

}  // namespace services
