// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/memory.hpp"

namespace clio::crash
{

const memory_region* region_list::find(std::uint64_t addr, std::uint64_t n) const noexcept
{
    if (n == 0 || items == nullptr)
    {
        return nullptr;
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        const memory_region& r = items[i];
        if (n <= r.size && addr >= r.base && addr - r.base <= r.size - n)
        {
            return &r;
        }
    }
    return nullptr;
}

bool region_list::read(std::uint64_t addr, void* dst, std::size_t n) const noexcept
{
    const memory_region* r = find(addr, n);
    if (r == nullptr)
    {
        return false;
    }
    const volatile std::uint8_t* src =
        r->map != nullptr
            ? r->map + (addr - r->base)
            : reinterpret_cast<const volatile std::uint8_t*>(static_cast<std::uintptr_t>(addr));
    auto* d = static_cast<std::uint8_t*>(dst);
    for (std::size_t i = 0; i < n; ++i)
    {
        d[i] = src[i];
    }
    return true;
}

bool region_list::read32(std::uint64_t addr, std::uint32_t& v) const noexcept
{
    std::uint8_t b[4];
    if (!read(addr, b, sizeof b))
    {
        return false;
    }
    v = static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8U) |
        (static_cast<std::uint32_t>(b[2]) << 16U) | (static_cast<std::uint32_t>(b[3]) << 24U);
    return true;
}

} // namespace clio::crash
