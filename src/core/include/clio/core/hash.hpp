// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Stable identity hashing. Event and module identities are FNV-1a 32-bit hashes of documented
// canonical strings (docs/EVENT_FORMAT.md), never memory addresses.

#pragma once

#include <cstddef>
#include <cstdint>

namespace clio
{

inline constexpr std::uint32_t k_fnv_offset = 2166136261U;
inline constexpr std::uint32_t k_fnv_prime = 16777619U;

[[nodiscard]] constexpr std::uint32_t fnv1a(const char* s, std::size_t n,
                                            std::uint32_t h = k_fnv_offset) noexcept
{
    for (std::size_t i = 0; i < n; ++i)
    {
        h ^= static_cast<std::uint8_t>(s[i]);
        h *= k_fnv_prime;
    }
    return h;
}

[[nodiscard]] constexpr std::uint32_t fnv1a_byte(std::uint8_t b, std::uint32_t h) noexcept
{
    h ^= b;
    h *= k_fnv_prime;
    return h;
}

[[nodiscard]] constexpr std::size_t cstr_len(const char* s) noexcept
{
    std::size_t n = 0;
    while (s[n] != '\0')
    {
        ++n;
    }
    return n;
}

// Module identity: 32-bit FNV-1a of the module name folded to 16 bits. 0 is reserved.
[[nodiscard]] constexpr std::uint16_t module_id(const char* name) noexcept
{
    const std::uint32_t h = fnv1a(name, cstr_len(name));
    auto id = static_cast<std::uint16_t>((h >> 16U) ^ (h & 0xFFFFU));
    return id == 0 ? std::uint16_t{1} : id;
}

} // namespace clio
