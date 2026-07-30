#include "services/SocketServerService.hpp"

#include "services/ConfigService.hpp"
#include "services/ConnectionManagerService.hpp"
#include "services/LatencyService.hpp"
#include "services/LoggerService.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <vector>

namespace services {

bool SocketServerService::init() {
    if (running_) {
        return true;
    }

    auto& cfg = ConfigService::instance().server();
    auto& log = LoggerService::instance();
    auto& conns = ConnectionManagerService::instance();
    conns.set_max_clients(cfg.max_clients);

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        log.error("socket() failed: {}", std::strerror(errno));
        return false;
    }

    int yes = 1;
    if (::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) < 0) {
        log.error("setsockopt(SO_REUSEADDR) failed: {}", std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (!set_nonblocking(listen_fd_)) {
        log.error("failed to set listen socket non-blocking");
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg.port);
    if (::inet_pton(AF_INET, cfg.host.c_str(), &addr.sin_addr) != 1) {
        log.error("invalid bind host: {}", cfg.host);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        log.error("bind({}:{}) failed: {}", cfg.host, cfg.port, std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::listen(listen_fd_, cfg.backlog) < 0) {
        log.error("listen() failed: {}", std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    log.info("SocketServer listening on {}:{}", cfg.host, cfg.port);
    return true;
}

bool SocketServerService::start() {
    if (running_ || listen_fd_ < 0) {
        return false;
    }
    running_ = true;
    worker_ = std::thread([this] { event_loop(); });
    LoggerService::instance().info("SocketServer event loop started");
    return true;
}

void SocketServerService::stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    if (worker_.joinable()) {
        worker_.join();
    }
}

void SocketServerService::shutdown() {
    stop();

    auto snapshot = ConnectionManagerService::instance().snapshot();
    for (const auto& c : snapshot) {
        close_client(c.fd);
    }

    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    LoggerService::instance().info("SocketServerService shut down");
}

bool SocketServerService::is_running() const noexcept { return running_; }

void SocketServerService::event_loop() {
    auto& log = LoggerService::instance();
    auto& cfg = ConfigService::instance().server();

    while (running_) {
        std::vector<pollfd> pfds;
        pfds.reserve(1 + ConnectionManagerService::instance().count());

        pfds.push_back(pollfd{.fd = listen_fd_, .events = POLLIN, .revents = 0});

        for (const auto& c : ConnectionManagerService::instance().snapshot()) {
            pfds.push_back(pollfd{.fd = c.fd, .events = POLLIN, .revents = 0});
        }

        const int ready = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 200);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            log.error("poll() failed: {}", std::strerror(errno));
            break;
        }
        if (ready == 0) {
            continue;
        }

        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            log.error("listen socket error/hangup");
            break;
        }
        if (pfds[0].revents & POLLIN) {
            accept_client();
        }

        for (std::size_t i = 1; i < pfds.size(); ++i) {
            const auto revents = pfds[i].revents;
            if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
                close_client(pfds[i].fd);
                continue;
            }
            if (revents & POLLIN) {
                handle_client_readable(pfds[i].fd);
            }
        }

        // Soft cap awareness — logged occasionally via count vs max.
        (void)cfg;
    }

    running_ = false;
}

void SocketServerService::accept_client() {
    auto& log = LoggerService::instance();
    auto& conns = ConnectionManagerService::instance();

    while (true) {
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        const int fd =
            ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            log.error("accept() failed: {}", std::strerror(errno));
            break;
        }

        if (!set_nonblocking(fd)) {
            log.warn("failed to set client fd {} non-blocking; closing", fd);
            ::close(fd);
            continue;
        }

        char ip[INET_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        const auto port = ntohs(peer.sin_port);

        auto conn = conns.add(fd, ip, port);
        if (!conn) {
            log.warn("max clients reached; rejecting {}:{}", ip, port);
            const std::string_view msg = "ERR max clients\n";
            send_all(fd, msg);
            ::close(fd);
            continue;
        }

        log.info("client #{} connected from {}:{} (fd={})", conn->id,
                 std::string_view{ip}, port, fd);
        send_all(fd, "WELCOME SocketServer C++20\n");
    }
}

void SocketServerService::handle_client_readable(int fd) {
    auto& log = LoggerService::instance();
    auto& conns = ConnectionManagerService::instance();
    auto& cfg = ConfigService::instance().server();

    auto maybe = conns.find_by_fd(fd);
    if (!maybe) {
        close_client(fd);
        return;
    }

    std::string buffer(cfg.recv_buffer_size, '\0');
    const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        log.warn("recv() on fd {} failed: {}", fd, std::strerror(errno));
        close_client(fd);
        return;
    }
    if (n == 0) {
        log.info("client #{} disconnected (fd={})", maybe->id, fd);
        close_client(fd);
        return;
    }

    buffer.resize(static_cast<std::size_t>(n));
    // Internal latency: post-recv processing through echo/order response send.
    {
        ScopedLatencyTimer timer;
        log.debug("client #{} sent {} bytes", maybe->id, n);
        std::string response{buffer};
        conns.dispatch_message(*maybe, buffer, response);
        send_all(fd, response);
    }
}

void SocketServerService::close_client(int fd) {
    ConnectionManagerService::instance().remove_by_fd(fd);
    if (fd >= 0) {
        ::close(fd);
    }
}

bool SocketServerService::set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

bool SocketServerService::send_all(int fd, std::string_view data) {
#if defined(__APPLE__)
    int nosigpipe = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, sizeof(nosigpipe));
    constexpr int kSendFlags = 0;
#else
    constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n =
            ::send(fd, data.data() + sent, data.size() - sent, kSendFlags);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace services
