#include "core/ServiceLocator.hpp"
#include "services/ConfigService.hpp"
#include "services/ConnectionManagerService.hpp"
#include "services/LatencyService.hpp"
#include "services/LoggerService.hpp"
#include "services/SocketServerService.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop = true; }

void print_usage(const char* argv0) {
    std::cerr << "Usage: " << argv0
              << " [--host 0.0.0.0] [--port 8080] [--backlog 128] "
                 "[--max-clients 1024]\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    using core::ServiceLocator;
    using services::ConfigService;
    using services::ConnectionManagerService;
    using services::LatencyService;
    using services::LoggerService;
    using services::LogLevel;
    using services::SocketServerService;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    auto& locator = ServiceLocator::instance();

    // Registration order = init order; shutdown is reverse.
    locator.register_service<LoggerService>();
    locator.register_service<ConfigService>();
    locator.register_service<LatencyService>();
    locator.register_service<ConnectionManagerService>();
    locator.register_service<SocketServerService>();

    auto& config = locator.get<ConfigService>();
    config.apply_cli(argc, argv);

    auto& logger = locator.get<LoggerService>();
    logger.set_level(LogLevel::Info);

    if (!locator.init_all()) {
        std::cerr << "Failed to initialize services\n";
        locator.shutdown_all();
        return EXIT_FAILURE;
    }

    auto& conns = locator.get<ConnectionManagerService>();
    conns.set_message_handler(
        [&](const services::ClientConnection& client, std::string_view payload) {
            logger.info("msg from #{} ({}:{}): {}", client.id, client.peer_addr,
                        client.peer_port,
                        payload.size() > 120
                            ? std::string{payload.substr(0, 117)} + "..."
                            : std::string{payload});
        });

    auto& server = locator.get<SocketServerService>();
    if (!server.start()) {
        logger.error("Failed to start SocketServerService");
        locator.shutdown_all();
        return EXIT_FAILURE;
    }

    logger.info("Server running — press Ctrl+C to stop");

    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    logger.info("Shutdown requested");

    auto& latency = locator.get<LatencyService>();
    const auto report = latency.report();
    logger.info(
        "latency samples={} min={:.2f}us p50={:.2f}us p90={:.2f}us "
        "p99={:.2f}us max={:.2f}us mean={:.2f}us",
        report.samples, report.min_us, report.p50_us, report.p90_us,
        report.p99_us, report.max_us, report.mean_us);
    if (!latency.write_json("latency_report.json")) {
        logger.warn("failed to write latency_report.json");
    } else {
        logger.info("wrote latency_report.json ({} samples)", report.samples);
    }

    locator.shutdown_all();
    return EXIT_SUCCESS;
}
