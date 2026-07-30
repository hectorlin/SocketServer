#pragma once

#include "core/IService.hpp"
#include "core/Singleton.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace services {

inline constexpr std::size_t kProcessOrderSize = 256;
/// Wire magic 'ORD1' (little-endian uint32).
inline constexpr std::uint32_t kProcessOrderMagic = 0x3144524Fu;

enum class OrderSide : std::uint8_t {
    Buy = 1,
    Sell = 2,
};

enum class OrderType : std::uint8_t {
    Limit = 1,
    Market = 2,
};

enum class OrderStatus : std::uint8_t {
    New = 0,
    Accepted = 1,
    Rejected = 2,
    Filled = 3,
};

/// Fixed 256-byte process-order wire/layout struct (packed).
#pragma pack(push, 1)
struct ProcessOrder {
    std::uint32_t magic{kProcessOrderMagic};  // 4
    std::uint16_t version{1};                 // 2
    std::uint16_t flags{0};                   // 2
    std::uint64_t order_id{0};                // 8
    std::uint64_t client_id{0};               // 8
    std::uint64_t timestamp_ns{0};            // 8
    char symbol[16]{};                        // 16
    OrderSide side{OrderSide::Buy};           // 1
    OrderType type{OrderType::Limit};         // 1
    OrderStatus status{OrderStatus::New};     // 1
    std::uint8_t reserved0{0};                // 1
    std::int64_t quantity{0};                 // 8
    std::int64_t price{0};                    // 8  (scaled, e.g. 1e8)
    char account[32]{};                       // 32
    char note[64]{};                          // 64
    std::uint8_t reserved[92]{};              // 92 → total 256
};
#pragma pack(pop)

static_assert(sizeof(ProcessOrder) == kProcessOrderSize,
              "ProcessOrder must be exactly 256 bytes");

[[nodiscard]] inline bool is_process_order_bytes(std::string_view bytes) noexcept {
    if (bytes.size() != kProcessOrderSize) {
        return false;
    }
    std::uint32_t magic = 0;
    std::memcpy(&magic, bytes.data(), sizeof(magic));
    return magic == kProcessOrderMagic;
}

[[nodiscard]] inline std::optional<ProcessOrder> parse_process_order(
    std::string_view bytes) {
    if (!is_process_order_bytes(bytes)) {
        return std::nullopt;
    }
    ProcessOrder order{};
    std::memcpy(&order, bytes.data(), kProcessOrderSize);
    return order;
}

[[nodiscard]] inline std::string serialize_process_order(const ProcessOrder& order) {
    std::string out(kProcessOrderSize, '\0');
    std::memcpy(out.data(), &order, kProcessOrderSize);
    return out;
}

[[nodiscard]] inline std::string_view symbol_view(const ProcessOrder& order) noexcept {
    const auto* end =
        std::find(std::begin(order.symbol), std::end(order.symbol), '\0');
    return {order.symbol, static_cast<std::size_t>(end - order.symbol)};
}

class OrderService final : public core::IService,
                           public core::Singleton<OrderService> {
    friend class core::Singleton<OrderService>;

public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "OrderService";
    }

    bool init() override {
        std::scoped_lock lock(mutex_);
        orders_.clear();
        orders_.reserve(capacity_);
        accepted_ = 0;
        rejected_ = 0;
        running_ = true;
        return true;
    }

    void shutdown() override {
        std::scoped_lock lock(mutex_);
        orders_.clear();
        running_ = false;
    }

    [[nodiscard]] bool is_running() const noexcept override { return running_; }

    void set_capacity(std::size_t n) noexcept { capacity_ = n; }
    void set_store_orders(bool enabled) noexcept { store_orders_ = enabled; }

    /// Validate and accept/reject an order. Optionally stores by order_id.
    [[nodiscard]] ProcessOrder process(ProcessOrder order) {
        if (!running_) {
            order.status = OrderStatus::Rejected;
            return order;
        }

        if (order.magic != kProcessOrderMagic || order.version == 0) {
            order.status = OrderStatus::Rejected;
            bump_rejected();
            return order;
        }

        const auto sym = symbol_view(order);
        if (sym.empty() || order.order_id == 0 || order.quantity <= 0) {
            order.status = OrderStatus::Rejected;
            bump_rejected();
            return order;
        }

        if (order.side != OrderSide::Buy && order.side != OrderSide::Sell) {
            order.status = OrderStatus::Rejected;
            bump_rejected();
            return order;
        }

        if (order.type == OrderType::Limit && order.price <= 0) {
            order.status = OrderStatus::Rejected;
            bump_rejected();
            return order;
        }

        order.status = OrderStatus::Accepted;
        {
            std::scoped_lock lock(mutex_);
            if (store_orders_) {
                orders_.insert_or_assign(order.order_id, order);
            }
            ++accepted_;
        }
        return order;
    }

    /// Process raw 256-byte payload; nullopt if not a ProcessOrder frame.
    [[nodiscard]] std::optional<ProcessOrder> process_bytes(std::string_view bytes) {
        auto parsed = parse_process_order(bytes);
        if (!parsed) {
            return std::nullopt;
        }
        return process(*parsed);
    }

    [[nodiscard]] std::optional<ProcessOrder> find(std::uint64_t order_id) const {
        std::scoped_lock lock(mutex_);
        auto it = orders_.find(order_id);
        if (it == orders_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t count() const {
        std::scoped_lock lock(mutex_);
        return orders_.size();
    }

    [[nodiscard]] std::uint64_t accepted_count() const {
        std::scoped_lock lock(mutex_);
        return accepted_;
    }

    [[nodiscard]] std::uint64_t rejected_count() const {
        std::scoped_lock lock(mutex_);
        return rejected_;
    }

    [[nodiscard]] std::vector<ProcessOrder> snapshot() const {
        std::scoped_lock lock(mutex_);
        std::vector<ProcessOrder> out;
        out.reserve(orders_.size());
        for (const auto& [_, order] : orders_) {
            out.push_back(order);
        }
        return out;
    }

private:
    OrderService() = default;

    void bump_rejected() {
        std::scoped_lock lock(mutex_);
        ++rejected_;
    }

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, ProcessOrder> orders_;
    std::size_t capacity_{131072};
    bool store_orders_{true};
    std::uint64_t accepted_{0};
    std::uint64_t rejected_{0};
    bool running_{false};
};

}  // namespace services
