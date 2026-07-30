#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace services {

struct ClientConnection {
    int fd{-1};
    std::uint64_t id{0};
    std::string peer_addr;
    std::uint16_t peer_port{0};
};

using MessageHandler = std::function<void(const ClientConnection& client,
                                              std::string_view payload,
                                              std::string& response)>;

class ConnectionManagerService final
    : public core::IService,
      public core::Singleton<ConnectionManagerService> {
    friend class core::Singleton<ConnectionManagerService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "ConnectionManagerService";
    }

    bool init() override {
        running_ = true;
        next_id_ = 1;
        return true;
    }

    void shutdown() override {
        std::scoped_lock lock(mutex_);
        clients_.clear();
        running_ = false;
    }

    [[nodiscard]] bool is_running() const noexcept override { return running_; }

    void set_max_clients(std::size_t max) noexcept { max_clients_ = max; }

    void set_message_handler(MessageHandler handler) {
        handler_ = std::move(handler);
    }

    [[nodiscard]] std::optional<ClientConnection> add(int fd,
                                                      std::string peer_addr,
                                                      std::uint16_t peer_port) {
        std::scoped_lock lock(mutex_);
        if (!running_ || clients_.size() >= max_clients_) {
            return std::nullopt;
        }
        ClientConnection conn{
            .fd = fd,
            .id = next_id_++,
            .peer_addr = std::move(peer_addr),
            .peer_port = peer_port,
        };
        clients_.emplace(conn.id, conn);
        fd_to_id_.emplace(fd, conn.id);
        return conn;
    }

    bool remove_by_fd(int fd) {
        std::scoped_lock lock(mutex_);
        auto it = fd_to_id_.find(fd);
        if (it == fd_to_id_.end()) {
            return false;
        }
        clients_.erase(it->second);
        fd_to_id_.erase(it);
        return true;
    }

    bool remove_by_id(std::uint64_t id) {
        std::scoped_lock lock(mutex_);
        auto it = clients_.find(id);
        if (it == clients_.end()) {
            return false;
        }
        fd_to_id_.erase(it->second.fd);
        clients_.erase(it);
        return true;
    }

    [[nodiscard]] std::optional<ClientConnection> find_by_fd(int fd) const {
        std::scoped_lock lock(mutex_);
        auto it = fd_to_id_.find(fd);
        if (it == fd_to_id_.end()) {
            return std::nullopt;
        }
        return clients_.at(it->second);
    }

    [[nodiscard]] std::size_t count() const {
        std::scoped_lock lock(mutex_);
        return clients_.size();
    }

    [[nodiscard]] std::vector<ClientConnection> snapshot() const {
        std::scoped_lock lock(mutex_);
        std::vector<ClientConnection> out;
        out.reserve(clients_.size());
        for (const auto& [_, c] : clients_) {
            out.push_back(c);
        }
        return out;
    }

    void dispatch_message(const ClientConnection& client,
                          std::string_view payload,
                          std::string& response) {
        if (handler_) {
            handler_(client, payload, response);
        }
    }

private:
    ConnectionManagerService() = default;

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, ClientConnection> clients_;
    std::unordered_map<int, std::uint64_t> fd_to_id_;
    MessageHandler handler_;
    std::uint64_t next_id_{1};
    std::size_t max_clients_{1024};
    bool running_{false};
};

}  // namespace services
