#include "services/OrderService.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    std::string host{"127.0.0.1"};
    std::uint16_t port{8080};
    std::size_t count{3000};
    std::string symbol{"AAPL"};
    std::int64_t quantity{100};
    std::int64_t price{15'000'000'000};  // scaled
    std::string out_json{"client_latency_report.json"};
};

void print_usage(const char* argv0) {
    std::cerr
        << "Usage: " << argv0
        << " [--host 127.0.0.1] [--port 8080] [--count 3000] "
           "[--symbol AAPL] [--qty 100] [--price 15000000000] "
           "[--out client_latency_report.json]\n";
}

Options parse_args(int argc, char* argv[]) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        auto next = [&]() -> std::string_view {
            if (i + 1 >= argc) {
                return {};
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            std::exit(0);
        } else if (arg == "--host") {
            opt.host = std::string{next()};
        } else if (arg == "--port") {
            opt.port = static_cast<std::uint16_t>(std::stoi(std::string{next()}));
        } else if (arg == "--count") {
            opt.count = static_cast<std::size_t>(std::stoul(std::string{next()}));
        } else if (arg == "--symbol") {
            opt.symbol = std::string{next()};
        } else if (arg == "--qty") {
            opt.quantity = std::stoll(std::string{next()});
        } else if (arg == "--price") {
            opt.price = std::stoll(std::string{next()});
        } else if (arg == "--out") {
            opt.out_json = std::string{next()};
        } else {
            std::cerr << "Unknown arg: " << arg << "\n";
            print_usage(argv[0]);
            std::exit(EXIT_FAILURE);
        }
    }
    return opt;
}

bool send_all(int fd, const void* data, std::size_t len) {
    const auto* p = static_cast<const char*>(data);
    std::size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, p + sent, len - sent, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool recv_exact(int fd, void* data, std::size_t len) {
    auto* p = static_cast<char*>(data);
    std::size_t got = 0;
    while (got < len) {
        const ssize_t n = ::recv(fd, p + got, len - got, 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

bool recv_until_newline(int fd, std::string& out) {
    out.clear();
    char ch = 0;
    while (true) {
        const ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) {
            return false;
        }
        out.push_back(ch);
        if (ch == '\n') {
            return true;
        }
        if (out.size() > 4096) {
            return false;
        }
    }
}

services::ProcessOrder make_order(const Options& opt, std::uint64_t order_id) {
    services::ProcessOrder order{};
    order.magic = services::kProcessOrderMagic;
    order.version = 1;
    order.order_id = order_id;
    order.client_id = 1;
    order.timestamp_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    std::memset(order.symbol, 0, sizeof(order.symbol));
    std::memcpy(order.symbol, opt.symbol.data(),
                std::min(opt.symbol.size(), sizeof(order.symbol) - 1));
    order.side = services::OrderSide::Buy;
    order.type = services::OrderType::Limit;
    order.status = services::OrderStatus::New;
    order.quantity = opt.quantity;
    order.price = opt.price;
    std::memcpy(order.account, "client.cpp", 10);
    return order;
}

double percentile(std::vector<double> sorted, double p) {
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

struct Report {
    std::uint64_t samples{0};
    std::uint64_t accepted{0};
    std::uint64_t rejected{0};
    double min_us{0};
    double max_us{0};
    double mean_us{0};
    double p50_us{0};
    double p90_us{0};
    double p99_us{0};
    double stddev_us{0};
    std::vector<std::pair<std::string, std::uint64_t>> histogram;
};

Report build_report(std::vector<double> samples,
                    std::uint64_t accepted,
                    std::uint64_t rejected) {
    Report r;
    r.samples = samples.size();
    r.accepted = accepted;
    r.rejected = rejected;
    if (samples.empty()) {
        return r;
    }
    std::sort(samples.begin(), samples.end());
    r.min_us = samples.front();
    r.max_us = samples.back();
    r.mean_us =
        std::accumulate(samples.begin(), samples.end(), 0.0) /
        static_cast<double>(samples.size());
    r.p50_us = percentile(samples, 0.50);
    r.p90_us = percentile(samples, 0.90);
    r.p99_us = percentile(samples, 0.99);
    double var = 0;
    for (double v : samples) {
        const double d = v - r.mean_us;
        var += d * d;
    }
    r.stddev_us = std::sqrt(var / static_cast<double>(samples.size()));

    static constexpr double edges[] = {10, 25, 50, 100, 250, 500, 1000, 2500};
    std::vector<std::uint64_t> counts(std::size(edges) + 1, 0);
    for (double us : samples) {
        std::size_t i = 0;
        while (i < std::size(edges) && us >= edges[i]) {
            ++i;
        }
        ++counts[i];
    }
    double prev = 0;
    for (std::size_t i = 0; i < std::size(edges); ++i) {
        r.histogram.emplace_back(
            std::to_string(static_cast<int>(prev)) + "-" +
                std::to_string(static_cast<int>(edges[i])) + "us",
            counts[i]);
        prev = edges[i];
    }
    r.histogram.emplace_back("2500us+", counts.back());
    return r;
}

void print_report(const Report& r, const Options& opt) {
    std::cout << "\n=== client.cpp ProcessOrder latency report ===\n";
    std::cout << "target=" << opt.host << ":" << opt.port
              << " frame=" << services::kProcessOrderSize << "B"
              << " symbol=" << opt.symbol << "\n";
    std::cout << "samples=" << r.samples << " accepted=" << r.accepted
              << " rejected=" << r.rejected << "\n";
    std::cout << std::fixed;
    std::cout.precision(2);
    std::cout << "RTT us: min=" << r.min_us << " p50=" << r.p50_us
              << " p90=" << r.p90_us << " p99=" << r.p99_us
              << " max=" << r.max_us << " mean=" << r.mean_us
              << " stddev=" << r.stddev_us << "\n";
    std::cout << "histogram:\n";
    for (const auto& [bucket, count] : r.histogram) {
        if (count == 0) {
            continue;
        }
        const double pct =
            100.0 * static_cast<double>(count) / static_cast<double>(r.samples);
        std::cout << "  " << bucket << ": " << count << " (" << pct << "%)\n";
    }
    std::cout << "==============================================\n";
}

bool write_json(const Report& r, const Options& opt) {
    std::ofstream out(opt.out_json);
    if (!out) {
        return false;
    }
    out << "{\n";
    out << "  \"metric\": \"client_process_order_rtt_us\",\n";
    out << "  \"definition\": \"send 256B ProcessOrder -> recv 256B response\",\n";
    out << "  \"client\": \"client.cpp\",\n";
    out << "  \"host\": \"" << opt.host << "\",\n";
    out << "  \"port\": " << opt.port << ",\n";
    out << "  \"symbol\": \"" << opt.symbol << "\",\n";
    out << "  \"samples\": " << r.samples << ",\n";
    out << "  \"accepted\": " << r.accepted << ",\n";
    out << "  \"rejected\": " << r.rejected << ",\n";
    out << "  \"min_us\": " << r.min_us << ",\n";
    out << "  \"max_us\": " << r.max_us << ",\n";
    out << "  \"mean_us\": " << r.mean_us << ",\n";
    out << "  \"p50_us\": " << r.p50_us << ",\n";
    out << "  \"p90_us\": " << r.p90_us << ",\n";
    out << "  \"p99_us\": " << r.p99_us << ",\n";
    out << "  \"stddev_us\": " << r.stddev_us << ",\n";
    out << "  \"histogram\": [\n";
    for (std::size_t i = 0; i < r.histogram.size(); ++i) {
        out << "    {\"bucket\": \"" << r.histogram[i].first
            << "\", \"count\": " << r.histogram[i].second << "}";
        out << (i + 1 < r.histogram.size() ? ",\n" : "\n");
    }
    out << "  ]\n}\n";
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    const Options opt = parse_args(argc, argv);

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        std::perror("socket");
        return EXIT_FAILURE;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(opt.port);
    if (::inet_pton(AF_INET, opt.host.c_str(), &addr.sin_addr) != 1) {
        std::cerr << "invalid host\n";
        ::close(fd);
        return EXIT_FAILURE;
    }

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::perror("connect");
        ::close(fd);
        return EXIT_FAILURE;
    }

    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    std::string welcome;
    if (!recv_until_newline(fd, welcome)) {
        std::cerr << "failed to read welcome\n";
        ::close(fd);
        return EXIT_FAILURE;
    }
    std::cout << "connected: " << welcome;

    std::vector<double> samples;
    samples.reserve(opt.count);
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;

    using clock = std::chrono::steady_clock;
    services::ProcessOrder reply{};

    for (std::size_t i = 0; i < opt.count; ++i) {
        const auto order = make_order(opt, static_cast<std::uint64_t>(i + 1));
        const auto t0 = clock::now();
        if (!send_all(fd, &order, sizeof(order))) {
            std::cerr << "send failed at i=" << i << "\n";
            break;
        }
        if (!recv_exact(fd, &reply, sizeof(reply))) {
            std::cerr << "recv failed at i=" << i << "\n";
            break;
        }
        const auto t1 = clock::now();
        samples.push_back(
            std::chrono::duration<double, std::micro>(t1 - t0).count());

        if (reply.status == services::OrderStatus::Accepted) {
            ++accepted;
        } else if (reply.status == services::OrderStatus::Rejected) {
            ++rejected;
        }
    }

    ::close(fd);

    const Report report = build_report(std::move(samples), accepted, rejected);
    print_report(report, opt);
    if (!write_json(report, opt)) {
        std::cerr << "failed to write " << opt.out_json << "\n";
        return EXIT_FAILURE;
    }
    std::cout << "wrote " << opt.out_json << "\n";
    return EXIT_SUCCESS;
}
