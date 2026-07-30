#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <chrono>
#include <format>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

namespace services {

enum class LogLevel { Debug, Info, Warn, Error };

class LoggerService final : public core::IService,
                            public core::Singleton<LoggerService> {
    friend class core::Singleton<LoggerService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "LoggerService";
    }

    bool init() override {
        running_ = true;
        info("LoggerService initialized");
        return true;
    }

    void shutdown() override {
        if (!running_) {
            return;
        }
        info("LoggerService shutting down");
        running_ = false;
    }

    [[nodiscard]] bool is_running() const noexcept override { return running_; }

    void set_level(LogLevel level) noexcept { min_level_ = level; }

    template <typename... Args>
    void log(LogLevel level, std::format_string<Args...> fmt, Args&&... args) {
        if (level < min_level_ || !running_) {
            return;
        }
        const auto msg = std::format(fmt, std::forward<Args>(args)...);
        write(level, msg);
    }

    template <typename... Args>
    void debug(std::format_string<Args...> fmt, Args&&... args) {
        log(LogLevel::Debug, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void info(std::format_string<Args...> fmt, Args&&... args) {
        log(LogLevel::Info, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void warn(std::format_string<Args...> fmt, Args&&... args) {
        log(LogLevel::Warn, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void error(std::format_string<Args...> fmt, Args&&... args) {
        log(LogLevel::Error, fmt, std::forward<Args>(args)...);
    }

private:
    LoggerService() = default;

    void write(LogLevel level, std::string_view message) {
        using clock = std::chrono::system_clock;
        const auto now = clock::now();
        const auto t = clock::to_time_t(now);
        std::tm tm{};
        localtime_r(&t, &tm);

        char time_buf[32];
        std::strftime(time_buf, sizeof(time_buf), "%F %T", &tm);

        std::scoped_lock lock(mutex_);
        std::ostream& out = (level >= LogLevel::Warn) ? std::cerr : std::cout;
        out << std::format("[{}] [{}] {}\n", std::string_view{time_buf},
                           level_name(level), message);
    }

    static constexpr std::string_view level_name(LogLevel level) noexcept {
        switch (level) {
            case LogLevel::Debug:
                return "DEBUG";
            case LogLevel::Info:
                return "INFO";
            case LogLevel::Warn:
                return "WARN";
            case LogLevel::Error:
                return "ERROR";
        }
        return "UNKNOWN";
    }

    std::mutex mutex_;
    LogLevel min_level_{LogLevel::Info};
    bool running_{false};
};

}  // namespace services
