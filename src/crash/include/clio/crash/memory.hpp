// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Memory-region allowlist. Crash capture dereferences target memory (exception frames, stack
// snapshots) only inside caller-configured regions, so a corrupt SP cannot turn the fault handler
// into a second fault.

#pragma once

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

struct memory_region
{
    std::uint64_t base = 0; // target address of the first byte
    std::uint64_t size = 0;
    // Host mapping of `base`. nullptr means the target address is directly dereferenceable (the
    // normal case on target). Tests map a synthetic 32-bit address space onto host buffers.
    const volatile std::uint8_t* map = nullptr;
};

struct region_list
{
    const memory_region* items = nullptr;
    std::size_t count = 0;

    // Region holding [addr, addr + n), or nullptr. Overflow safe; n == 0 is never contained.
    [[nodiscard]] const memory_region* find(std::uint64_t addr, std::uint64_t n) const noexcept;
    [[nodiscard]] bool contains(std::uint64_t addr, std::uint64_t n) const noexcept
    {
        return find(addr, n) != nullptr;
    }
    // Copies n bytes when the whole range lies inside one region; returns false otherwise and
    // touches no memory.
    bool read(std::uint64_t addr, void* dst, std::size_t n) const noexcept;
    bool read32(std::uint64_t addr, std::uint32_t& v) const noexcept;
};

} // namespace clio::crash
