#pragma once

#include <cstddef>
#include <cstdint>

namespace Kerberos {

inline namespace Literals {

inline namespace ByteLiterals {

constexpr uint64_t operator""_KiB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1024ULL;
}

constexpr uint64_t operator""_MiB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1024ULL * 1024ULL;
}

constexpr uint64_t operator""_GiB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1024ULL * 1024ULL * 1024ULL;
}

constexpr uint64_t operator""_KiB(const long double value) noexcept 
{
    return static_cast<uint64_t>(value * 1024.0L);
}

constexpr uint64_t operator""_MiB(const long double value) noexcept 
{
    return static_cast<uint64_t>(value * 1024.0L * 1024.0L);
}

constexpr uint64_t operator""_GiB(const long double value) noexcept 
{
    return static_cast<uint64_t>(value * 1024.0L * 1024.0L * 1024.0L);
}

constexpr uint64_t operator""_KB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1000ULL;
}

constexpr uint64_t operator""_MB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1000ULL * 1000ULL;
}

constexpr uint64_t operator""_GB(const uint64_t value) noexcept
{
    return static_cast<uint64_t>(value) * 1000ULL * 1000ULL * 1000ULL;
}

constexpr uint64_t operator""_KB(const long double value) noexcept
{
    return static_cast<uint64_t>(value * 1000.0L);
}

constexpr uint64_t operator""_MB(const long double value) noexcept
{
    return static_cast<uint64_t>(value * 1000.0L * 1000.0L);
}

constexpr uint64_t operator""_GB(const long double value) noexcept
{
    return static_cast<uint64_t>(value * 1000.0L * 1000.0L * 1000.0L);
}

}

}

}