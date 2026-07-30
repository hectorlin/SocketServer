#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

namespace services {

/// TCP echo-capable socket server driven by a background accept/read loop.
class SocketServerService final : public core::IService,
                                  public core::Singleton<SocketServerService> {
    friend class core::Singleton<SocketServerService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "SocketServerService";
    }

    bool init() override;
    void shutdown() override;
    [[nodiscard]] bool is_running() const noexcept override;

    /// Non-blocking: starts the I/O thread after bind/listen succeed.
    bool start();

    void stop();

    [[nodiscard]] int listen_fd() const noexcept { return listen_fd_; }

private:
    SocketServerService() = default;

    void event_loop();
    void accept_client();
    void handle_client_readable(int fd);
    void close_client(int fd);
    bool set_nonblocking(int fd);
    bool send_all(int fd, std::string_view data);

    int listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread worker_;
};

}  // namespace services
