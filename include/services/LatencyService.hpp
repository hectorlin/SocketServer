#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace services {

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

/// Collects server-side handle latency (recv → echo send complete).
class LatencyService final : public core::IService,
                             public core::Singleton<LatencyService> {
    friend class core::Singleton<LatencyService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "LatencyService";
    }

    bool init() override {
        std::scoped_lock lock(mutex_);
        running_ = true;
        samples_.clear();
        samples_.reserve(capacity_);
        return true;
    }

    void shutdown() override {
        running_ = false;
    }

    [[nodiscard]] bool is_running() const noexcept override { return running_; }

    void set_capacity(std::size_t n) noexcept { capacity_ = n; }

    void record_us(double us) {
        if (!running_ || us < 0) {
            return;
        }
        std::scoped_lock lock(mutex_);
        // Avoid realloc spikes: drop once capacity is reached.
        if (samples_.size() >= samples_.capacity()) {
            return;
        }
        samples_.push_back(us);
    }

    [[nodiscard]] LatencyReport report() const {
        std::scoped_lock lock(mutex_);
        LatencyReport r;
        if (samples_.empty()) {
            return r;
        }

        auto sorted = samples_;
        std::sort(sorted.begin(), sorted.end());
        r.samples = sorted.size();
        r.min_us = sorted.front();
        r.max_us = sorted.back();
        const double sum =
            std::accumulate(sorted.begin(), sorted.end(), 0.0);
        r.mean_us = sum / static_cast<double>(sorted.size());
        r.p50_us = percentile(sorted, 0.50);
        r.p90_us = percentile(sorted, 0.90);
        r.p99_us = percentile(sorted, 0.99);

        double var = 0.0;
        for (double v : sorted) {
            const double d = v - r.mean_us;
            var += d * d;
        }
        r.stddev_us = std::sqrt(var / static_cast<double>(sorted.size()));
        return r;
    }

    /// Histogram buckets in microseconds: [0,10), [10,25), ... , [1000,+inf)
    [[nodiscard]] std::vector<std::pair<std::string, std::uint64_t>>
    histogram() const {
        static constexpr double edges[] = {10, 25, 50, 100, 250, 500, 1000};
        std::vector<std::uint64_t> counts(std::size(edges) + 1, 0);

        std::scoped_lock lock(mutex_);
        for (double us : samples_) {
            std::size_t i = 0;
            while (i < std::size(edges) && us >= edges[i]) {
                ++i;
            }
            ++counts[i];
        }

        std::vector<std::pair<std::string, std::uint64_t>> out;
        double prev = 0;
        for (std::size_t i = 0; i < std::size(edges); ++i) {
            out.emplace_back(
                std::to_string(static_cast<int>(prev)) + "-" +
                    std::to_string(static_cast<int>(edges[i])) + "us",
                counts[i]);
            prev = edges[i];
        }
        out.emplace_back("1000us+", counts.back());
        return out;
    }

    bool write_json(const std::string& path) const {
        const auto r = report();
        const auto hist = histogram();

        std::ofstream out(path);
        if (!out) {
            return false;
        }

        out << "{\n";
        out << "  \"metric\": \"internal_handle_latency_us\",\n";
        out << "  \"definition\": \"recv() return -> send_all() complete\",\n";
        out << "  \"samples\": " << r.samples << ",\n";
        out << "  \"min_us\": " << r.min_us << ",\n";
        out << "  \"max_us\": " << r.max_us << ",\n";
        out << "  \"mean_us\": " << r.mean_us << ",\n";
        out << "  \"p50_us\": " << r.p50_us << ",\n";
        out << "  \"p90_us\": " << r.p90_us << ",\n";
        out << "  \"p99_us\": " << r.p99_us << ",\n";
        out << "  \"stddev_us\": " << r.stddev_us << ",\n";
        out << "  \"histogram\": [\n";
        for (std::size_t i = 0; i < hist.size(); ++i) {
            out << "    {\"bucket\": \"" << hist[i].first
                << "\", \"count\": " << hist[i].second << "}";
            out << (i + 1 < hist.size() ? ",\n" : "\n");
        }
        out << "  ]\n";
        out << "}\n";
        return true;
    }

    [[nodiscard]] std::size_t sample_count() const {
        std::scoped_lock lock(mutex_);
        return samples_.size();
    }

private:
    LatencyService() = default;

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

    mutable std::mutex mutex_;
    std::vector<double> samples_;
    std::size_t capacity_{131072};
    bool running_{false};
};

/// RAII timer that records elapsed microseconds into LatencyService.
class ScopedLatencyTimer {
public:
    ScopedLatencyTimer() : start_(std::chrono::steady_clock::now()) {}

    ~ScopedLatencyTimer() {
        const auto end = std::chrono::steady_clock::now();
        const auto us =
            std::chrono::duration<double, std::micro>(end - start_).count();
        LatencyService::instance().record_us(us);
    }

    ScopedLatencyTimer(const ScopedLatencyTimer&) = delete;
    ScopedLatencyTimer& operator=(const ScopedLatencyTimer&) = delete;

private:
    std::chrono::steady_clock::time_point start_;
};

}  // namespace services
