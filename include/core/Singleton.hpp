#pragma once

#include <type_traits>
#include <utility>

namespace core {

template <typename T>
class Singleton {
public:
    Singleton(const Singleton&) = delete;
    Singleton& operator=(const Singleton&) = delete;
    Singleton(Singleton&&) = delete;
    Singleton& operator=(Singleton&&) = delete;

    [[nodiscard]] static T& instance() {
        static T inst;
        return inst;
    }

protected:
    Singleton() = default;
    ~Singleton() = default;
};

template <typename T>
concept SingletonLike = requires {
    { T::instance() } -> std::same_as<T&>;
};

}  // namespace core
