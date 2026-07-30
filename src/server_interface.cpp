#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <csignal>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpc {

struct LatencyReport {
    std::uint64_t samples{0};
    double min_us{0};
    double max_us{0};
    double mean_us{0};
    double p50_us{0};
    double p90_us{0};
    double p99_us{0};
    double stddev_us{0};
};

class LatencyStats {
public:
    explicit LatencyStats(std::size_t capacity = 131072) {
        samples_.reserve(capacity);
    }

    void record_us(double us) {
        if (us < 0) {
            return;
        }
        std::scoped_lock lock(mu_);
        if (samples_.size() >= samples_.capacity()) {
            return;
        }
        samples_.push_back(us);
    }

    [[nodiscard]] LatencyReport report() const {
        std::scoped_lock lock(mu_);
        LatencyReport r;
        if (samples_.empty()) {
            return r;
        }
        auto sorted = samples_;
        std::sort(sorted.begin(), sorted.end());
        r.samples = sorted.size();
        r.min_us = sorted.front();
        r.max_us = sorted.back();
        r.mean_us = std::accumulate(sorted.begin(), sorted.end(), 0.0) /
                    static_cast<double>(sorted.size());
        r.p50_us = percentile(sorted, 0.50);
        r.p90_us = percentile(sorted, 0.90);
        r.p99_us = percentile(sorted, 0.99);
        double var = 0;
        for (double v : sorted) {
            const double d = v - r.mean_us;
            var += d * d;
        }
        r.stddev_us = std::sqrt(var / static_cast<double>(sorted.size()));
        return r;
    }

    bool write_json(const std::string& path) const {
        const auto r = report();
        std::ofstream out(path);
        if (!out) {
            return false;
        }
        out << "{\n"
            << "  \"metric\": \"server_interface_internal_handle_us\",\n"
            << "  \"definition\": \"dispatch handler -> send_all complete\",\n"
            << "  \"samples\": " << r.samples << ",\n"
            << "  \"min_us\": " << r.min_us << ",\n"
            << "  \"max_us\": " << r.max_us << ",\n"
            << "  \"mean_us\": " << r.mean_us << ",\n"
            << "  \"p50_us\": " << r.p50_us << ",\n"
            << "  \"p90_us\": " << r.p90_us << ",\n"
            << "  \"p99_us\": " << r.p99_us << ",\n"
            << "  \"stddev_us\": " << r.stddev_us << "\n"
            << "}\n";
        return true;
    }

private:
    static double percentile(const std::vector<double>& sorted, double p) {
        if (sorted.empty()) {
            return 0;
        }
        const double idx = p * static_cast<double>(sorted.size() - 1);
        const auto lo = static_cast<std::size_t>(std::floor(idx));
        const auto hi = static_cast<std::size_t>(std::ceil(idx));
        if (lo == hi) {
            return sorted[lo];
        }
        const double w = idx - static_cast<double>(lo);
        return sorted[lo] * (1.0 - w) + sorted[hi] * w;
    }

    mutable std::mutex mu_;
    std::vector<double> samples_;
};

enum class StatusCode : std::int32_t {
    OK = 0,
    CANCELLED = 1,
    UNKNOWN = 2,
    INVALID_ARGUMENT = 3,
    NOT_FOUND = 5,
    ALREADY_EXISTS = 6,
    PERMISSION_DENIED = 7,
    RESOURCE_EXHAUSTED = 8,
    FAILED_PRECONDITION = 9,
    ABORTED = 10,
    UNIMPLEMENTED = 12,
    INTERNAL = 13,
    UNAVAILABLE = 14,
};

class Status {
public:
    Status() = default;
    Status(StatusCode code, std::string msg = {})
        : code_(code), message_(std::move(msg)) {}

    [[nodiscard]] static Status OK() { return {}; }
    [[nodiscard]] bool ok() const noexcept { return code_ == StatusCode::OK; }
    [[nodiscard]] StatusCode error_code() const noexcept { return code_; }
    [[nodiscard]] std::string_view error_message() const noexcept {
        return message_;
    }

private:
    StatusCode code_{StatusCode::OK};
    std::string message_;
};

class ServerContext {
public:
    void set_peer(std::string peer) { peer_ = std::move(peer); }
    [[nodiscard]] std::string_view peer() const noexcept { return peer_; }

    void AddMetadata(std::string key, std::string value) {
        metadata_.emplace(std::move(key), std::move(value));
    }

    [[nodiscard]] std::optional<std::string_view> ClientMetadata(
        std::string_view key) const {
        auto it = metadata_.find(std::string{key});
        if (it == metadata_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

private:
    std::string peer_;
    std::unordered_map<std::string, std::string> metadata_;
};

using UnaryHandler = std::function<Status(ServerContext*,
                                          std::string_view request,
                                          std::string* response)>;

struct RpcMethod {
    std::uint16_t method_id{0};
    std::string full_name;
    UnaryHandler handler;
};

class Service {
public:
    virtual ~Service() = default;
    [[nodiscard]] virtual std::string_view service_full_name() const = 0;

    void AddMethod(std::uint16_t id, std::string name, UnaryHandler handler) {
        methods_.push_back(RpcMethod{id, std::move(name), std::move(handler)});
    }

    [[nodiscard]] const std::vector<RpcMethod>& methods() const noexcept {
        return methods_;
    }

private:
    std::vector<RpcMethod> methods_;
};

#pragma pack(push, 1)
struct FrameHeader {
    std::uint32_t magic;
    std::uint16_t method_id;
    std::int32_t status;
    std::uint32_t payload_len;
};
#pragma pack(pop)

inline constexpr std::uint32_t kRpcMagic = 0x31504352u;  // 'RPC1'
inline constexpr std::size_t kFrameHeaderSize = sizeof(FrameHeader);
static_assert(kFrameHeaderSize == 14);

class Server {
public:
    explicit Server(std::vector<Service*> services,
                    std::string host,
                    std::uint16_t port,
                    int backlog,
                    std::size_t latency_capacity = 131072)
        : services_(std::move(services)),
          host_(std::move(host)),
          port_(port),
          backlog_(backlog),
          latency_(latency_capacity) {
        for (auto* svc : services_) {
            for (const auto& m : svc->methods()) {
                dispatch_.emplace(m.method_id, &m);
            }
        }
    }

    ~Server() { Shutdown(); }

    [[nodiscard]] bool Start() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            return false;
        }
        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (!set_nonblocking(listen_fd_)) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        if (::inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) <
                0 ||
            ::listen(listen_fd_, backlog_) < 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }

        running_ = true;
        worker_ = std::thread([this] { event_loop(); });
        return true;
    }

    void Wait() {
        while (running_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    void Shutdown() {
        if (!running_) {
            return;
        }
        running_ = false;
        if (worker_.joinable()) {
            worker_.join();
        }
        for (int fd : clients_) {
            ::close(fd);
        }
        clients_.clear();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
    }

    [[nodiscard]] bool running() const noexcept { return running_; }

    [[nodiscard]] const LatencyStats& latency() const noexcept { return latency_; }

private:
    static bool set_nonblocking(int fd) {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
    }

    static bool send_all(int fd, const void* data, std::size_t len) {
#if defined(__APPLE__)
        int nosig = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif
        const auto* p = static_cast<const char*>(data);
        std::size_t sent = 0;
        while (sent < len) {
            const ssize_t n = ::send(fd, p + sent, len - sent, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                    continue;
                }
                return false;
            }
            if (n == 0) {
                return false;
            }
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    void event_loop() {
        while (running_) {
            std::vector<pollfd> pfds;
            pfds.reserve(1 + clients_.size());
            pfds.push_back({listen_fd_, POLLIN, 0});
            for (int fd : clients_) {
                pfds.push_back({fd, POLLIN, 0});
            }

            const int ready =
                ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 200);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (ready == 0) {
                continue;
            }

            if (pfds[0].revents & POLLIN) {
                accept_clients();
            }

            for (std::size_t i = 1; i < pfds.size(); ++i) {
                const int fd = pfds[i].fd;
                if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    close_client(fd);
                    continue;
                }
                if (pfds[i].revents & POLLIN) {
                    if (!handle_rpc(fd)) {
                        close_client(fd);
                    }
                }
            }
        }
        running_ = false;
    }

    void accept_clients() {
        while (true) {
            sockaddr_in peer{};
            socklen_t len = sizeof(peer);
            const int fd =
                ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len);
            if (fd < 0) {
                break;
            }
            set_nonblocking(fd);
            int one = 1;
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            clients_.push_back(fd);
            char ip[INET_ADDRSTRLEN]{};
            ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
            peer_by_fd_[fd] =
                std::string{ip} + ":" + std::to_string(ntohs(peer.sin_port));
        }
    }

    void close_client(int fd) {
        ::close(fd);
        peer_by_fd_.erase(fd);
        clients_.erase(std::remove(clients_.begin(), clients_.end(), fd),
                       clients_.end());
        buf_by_fd_.erase(fd);
    }

    bool handle_rpc(int fd) {
        auto& buf = buf_by_fd_[fd];
        char tmp[4096];
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
        if (n == 0) {
            return false;
        }
        buf.append(tmp, static_cast<std::size_t>(n));

        while (true) {
            if (buf.size() < kFrameHeaderSize) {
                return true;
            }
            FrameHeader hdr{};
            std::memcpy(&hdr, buf.data(), kFrameHeaderSize);
            if (hdr.magic != kRpcMagic) {
                return false;
            }
            const std::size_t need =
                kFrameHeaderSize + static_cast<std::size_t>(hdr.payload_len);
            if (buf.size() < need) {
                return true;
            }

            const std::string_view payload(buf.data() + kFrameHeaderSize,
                                           hdr.payload_len);
            ServerContext ctx;
            ctx.set_peer(peer_by_fd_[fd]);

            const auto t0 = std::chrono::steady_clock::now();
            std::string response;
            Status st = Status(StatusCode::UNIMPLEMENTED, "unknown method");
            if (auto it = dispatch_.find(hdr.method_id); it != dispatch_.end()) {
                st = it->second->handler(&ctx, payload, &response);
            }

            FrameHeader rhdr{
                .magic = kRpcMagic,
                .method_id = hdr.method_id,
                .status = static_cast<std::int32_t>(st.error_code()),
                .payload_len = static_cast<std::uint32_t>(response.size()),
            };
            if (!send_all(fd, &rhdr, sizeof(rhdr)) ||
                (!response.empty() &&
                 !send_all(fd, response.data(), response.size()))) {
                return false;
            }
            const auto t1 = std::chrono::steady_clock::now();
            latency_.record_us(
                std::chrono::duration<double, std::micro>(t1 - t0).count());

            buf.erase(0, need);
        }
    }

    std::vector<Service*> services_;
    std::unordered_map<std::uint16_t, const RpcMethod*> dispatch_;
    std::string host_;
    std::uint16_t port_{0};
    int backlog_{128};
    int listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread worker_;
    std::vector<int> clients_;
    std::unordered_map<int, std::string> peer_by_fd_;
    std::unordered_map<int, std::string> buf_by_fd_;
    LatencyStats latency_;
};

class ServerBuilder {
public:
    ServerBuilder& AddListeningPort(std::string host, std::uint16_t port,
                                    int backlog = 128) {
        host_ = std::move(host);
        port_ = port;
        backlog_ = backlog;
        return *this;
    }

    ServerBuilder& RegisterService(Service* service) {
        services_.push_back(service);
        return *this;
    }

    [[nodiscard]] std::unique_ptr<Server> BuildAndStart() {
        auto server =
            std::make_unique<Server>(services_, host_, port_, backlog_);
        if (!server->Start()) {
            return nullptr;
        }
        return server;
    }

private:
    std::vector<Service*> services_;
    std::string host_{"0.0.0.0"};
    std::uint16_t port_{50051};
    int backlog_{128};
};

}  // namespace rpc

namespace order {

inline constexpr std::size_t kProcessOrderSize = 256;
inline constexpr std::uint32_t kProcessOrderMagic = 0x3144524Fu;
inline constexpr std::uint16_t kMethodProcess = 1;
inline constexpr std::uint16_t kMethodGet = 2;
inline constexpr std::uint16_t kMethodPing = 3;

enum class Side : std::uint8_t { Buy = 1, Sell = 2 };
enum class Type : std::uint8_t { Limit = 1, Market = 2 };
enum class OrdStatus : std::uint8_t {
    New = 0,
    Accepted = 1,
    Rejected = 2,
    Filled = 3
};

#pragma pack(push, 1)
struct ProcessOrder {
    std::uint32_t magic{kProcessOrderMagic};
    std::uint16_t version{1};
    std::uint16_t flags{0};
    std::uint64_t order_id{0};
    std::uint64_t client_id{0};
    std::uint64_t timestamp_ns{0};
    char symbol[16]{};
    Side side{Side::Buy};
    Type type{Type::Limit};
    OrdStatus status{OrdStatus::New};
    std::uint8_t reserved0{0};
    std::int64_t quantity{0};
    std::int64_t price{0};
    char account[32]{};
    char note[64]{};
    std::uint8_t reserved[92]{};
};
#pragma pack(pop)
static_assert(sizeof(ProcessOrder) == kProcessOrderSize);

#pragma pack(push, 1)
struct GetOrderRequest {
    std::uint64_t order_id{0};
};
struct PingRequest {
    std::uint64_t nonce{0};
};
struct PingReply {
    std::uint64_t nonce{0};
    std::uint64_t server_ns{0};
};
#pragma pack(pop)

class OrderService : public rpc::Service {
public:
    OrderService() {
        AddMethod(kMethodProcess, "/order.OrderService/Process",
                  [this](rpc::ServerContext* ctx, std::string_view req,
                         std::string* resp) {
                      return CallProcess(ctx, req, resp);
                  });
        AddMethod(kMethodGet, "/order.OrderService/Get",
                  [this](rpc::ServerContext* ctx, std::string_view req,
                         std::string* resp) {
                      return CallGet(ctx, req, resp);
                  });
        AddMethod(kMethodPing, "/order.OrderService/Ping",
                  [this](rpc::ServerContext* ctx, std::string_view req,
                         std::string* resp) {
                      return CallPing(ctx, req, resp);
                  });
    }

    [[nodiscard]] std::string_view service_full_name() const override {
        return "order.OrderService";
    }

    virtual rpc::Status Process(rpc::ServerContext* ctx,
                                const ProcessOrder* request,
                                ProcessOrder* reply) = 0;
    virtual rpc::Status Get(rpc::ServerContext* ctx,
                            const GetOrderRequest* request,
                            ProcessOrder* reply) = 0;
    virtual rpc::Status Ping(rpc::ServerContext* ctx, const PingRequest* request,
                             PingReply* reply) = 0;

private:
    rpc::Status CallProcess(rpc::ServerContext* ctx, std::string_view req,
                            std::string* resp) {
        if (req.size() != kProcessOrderSize) {
            return {rpc::StatusCode::INVALID_ARGUMENT, "bad ProcessOrder size"};
        }
        ProcessOrder in{};
        ProcessOrder out{};
        std::memcpy(&in, req.data(), kProcessOrderSize);
        const rpc::Status st = Process(ctx, &in, &out);
        if (st.ok()) {
            resp->assign(reinterpret_cast<const char*>(&out), kProcessOrderSize);
        }
        return st;
    }

    rpc::Status CallGet(rpc::ServerContext* ctx, std::string_view req,
                        std::string* resp) {
        if (req.size() != sizeof(GetOrderRequest)) {
            return {rpc::StatusCode::INVALID_ARGUMENT, "bad GetOrderRequest"};
        }
        GetOrderRequest in{};
        ProcessOrder out{};
        std::memcpy(&in, req.data(), sizeof(in));
        const rpc::Status st = Get(ctx, &in, &out);
        if (st.ok()) {
            resp->assign(reinterpret_cast<const char*>(&out), kProcessOrderSize);
        }
        return st;
    }

    rpc::Status CallPing(rpc::ServerContext* ctx, std::string_view req,
                         std::string* resp) {
        if (req.size() != sizeof(PingRequest)) {
            return {rpc::StatusCode::INVALID_ARGUMENT, "bad PingRequest"};
        }
        PingRequest in{};
        PingReply out{};
        std::memcpy(&in, req.data(), sizeof(in));
        const rpc::Status st = Ping(ctx, &in, &out);
        if (st.ok()) {
            resp->assign(reinterpret_cast<const char*>(&out), sizeof(out));
        }
        return st;
    }
};

class OrderServiceImpl final : public OrderService {
public:
    explicit OrderServiceImpl(std::size_t capacity = 131072,
                              bool store = true)
        : store_(store) {
        orders_.reserve(capacity);
    }

    rpc::Status Process(rpc::ServerContext*, const ProcessOrder* request,
                        ProcessOrder* reply) override {
        *reply = *request;
        if (request->magic != kProcessOrderMagic || request->version == 0 ||
            request->order_id == 0 || request->quantity <= 0 ||
            request->symbol[0] == '\0') {
            reply->status = OrdStatus::Rejected;
            ++rejected_;
            return rpc::Status::OK();
        }
        if (request->side != Side::Buy && request->side != Side::Sell) {
            reply->status = OrdStatus::Rejected;
            ++rejected_;
            return rpc::Status::OK();
        }
        if (request->type == Type::Limit && request->price <= 0) {
            reply->status = OrdStatus::Rejected;
            ++rejected_;
            return rpc::Status::OK();
        }

        reply->status = OrdStatus::Accepted;
        ++accepted_;
        if (store_) {
            std::scoped_lock lock(mu_);
            orders_.insert_or_assign(reply->order_id, *reply);
        }
        return rpc::Status::OK();
    }

    rpc::Status Get(rpc::ServerContext*, const GetOrderRequest* request,
                    ProcessOrder* reply) override {
        std::scoped_lock lock(mu_);
        auto it = orders_.find(request->order_id);
        if (it == orders_.end()) {
            return {rpc::StatusCode::NOT_FOUND, "order not found"};
        }
        *reply = it->second;
        return rpc::Status::OK();
    }

    rpc::Status Ping(rpc::ServerContext*, const PingRequest* request,
                     PingReply* reply) override {
        reply->nonce = request->nonce;
        reply->server_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        return rpc::Status::OK();
    }

    [[nodiscard]] std::uint64_t accepted() const noexcept { return accepted_; }
    [[nodiscard]] std::uint64_t rejected() const noexcept { return rejected_; }
    [[nodiscard]] std::size_t stored() const {
        std::scoped_lock lock(mu_);
        return orders_.size();
    }

private:
    mutable std::mutex mu_;
    std::unordered_map<std::uint64_t, ProcessOrder> orders_;
    bool store_{true};
    std::uint64_t accepted_{0};
    std::uint64_t rejected_{0};
};

}  // namespace order

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

void usage(const char* argv0) {
    std::cerr << "Usage: " << argv0
              << " [--host 0.0.0.0] [--port 50051] [--order-capacity 131072] "
                 "[--no-store-orders]\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string host = "0.0.0.0";
    std::uint16_t port = 50051;
    std::size_t capacity = 131072;
    bool store = true;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        auto next = [&]() -> std::string_view {
            return (i + 1 < argc) ? argv[++i] : std::string_view{};
        };
        if (arg == "-h" || arg == "--help") {
            usage(argv[0]);
            return 0;
        } else if (arg == "--host") {
            host = std::string{next()};
        } else if (arg == "--port") {
            port = static_cast<std::uint16_t>(std::stoi(std::string{next()}));
        } else if (arg == "--order-capacity") {
            capacity = static_cast<std::size_t>(std::stoul(std::string{next()}));
        } else if (arg == "--no-store-orders") {
            store = false;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    order::OrderServiceImpl service(capacity, store);

    rpc::ServerBuilder builder;
    builder.AddListeningPort(host, port).RegisterService(&service);
    auto server = builder.BuildAndStart();
    if (!server) {
        std::cerr << "failed to start\n";
        return 1;
    }

    std::cout << "server_interface listening " << host << ":" << port
              << " service=" << service.service_full_name()
              << " methods=Process,Get,Ping\n";

    while (!g_stop && server->running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    server->Shutdown();
    const auto lat = server->latency().report();
    std::cout << "accepted=" << service.accepted()
              << " rejected=" << service.rejected()
              << " stored=" << service.stored() << "\n";
    std::cout << std::fixed;
    std::cout.precision(2);
    std::cout << "internal_latency samples=" << lat.samples
              << " min=" << lat.min_us << "us p50=" << lat.p50_us
              << "us p90=" << lat.p90_us << "us p99=" << lat.p99_us
              << "us max=" << lat.max_us << "us mean=" << lat.mean_us << "us\n";
    if (server->latency().write_json("server_interface_internal_latency.json")) {
        std::cout << "wrote server_interface_internal_latency.json\n";
    }
    return 0;
}
