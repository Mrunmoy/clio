// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Injected time and execution-context sources.
//
// Clio never reads a clock or queries a scheduler on its own. A deployment supplies these
// sources; without them records carry sequence numbers only and no timestamp is invented.

#pragma once

#include <cstdint>

namespace clio
{

enum class clock_kind : std::uint8_t
{
    raw_counter = 0,  // free-running hardware counter, arbitrary epoch
    monotonic = 1,    // monotonic since an unspecified point (usually boot)
    realtime_unix = 2 // nanosecond-scaled ticks since 1970-01-01T00:00:00Z (UTC)
};

enum class sync_state : std::uint8_t
{
    unsynchronised = 0,
    synchronised = 1,
    holdover = 2,
    unknown = 3
};

// Describes how ticks in one clock domain map to time. Carried in session metadata so host tools
// can convert and compare domains; never assumed equal across devices.
struct clock_domain
{
    std::uint8_t id = 0;
    clock_kind kind = clock_kind::raw_counter;
    sync_state sync = sync_state::unknown;
    std::uint8_t counter_bits = 64;   // provider wraps at 2^counter_bits
    std::uint64_t frequency_hz = 0;   // 0 = unknown
    std::uint32_t uncertainty_ns = 0; // 0xFFFFFFFF = unknown
};

// Raw timestamp read. Must be callable from every context in which it is installed (document
// ISR safety of the provider). Returns ticks of `domain`.
struct clock_source
{
    std::uint64_t (*read)(void* ctx) noexcept = nullptr;
    void* ctx = nullptr;
    clock_domain domain{};

    [[nodiscard]] bool valid() const noexcept
    {
        return read != nullptr;
    }
    [[nodiscard]] std::uint64_t now() const noexcept
    {
        return read(ctx);
    }
};

// Execution context identity. Every function pointer is optional.
struct context_source
{
    std::uint32_t (*context_id)(void* ctx) noexcept = nullptr; // thread / task / process id
    std::uint8_t (*core_id)(void* ctx) noexcept = nullptr;
    bool (*in_interrupt)(void* ctx) noexcept = nullptr;
    std::uint16_t (*interrupt_id)(void* ctx) noexcept = nullptr;
    void* ctx = nullptr;
};

// Extends a narrow wrapping counter to 64 bits. Correct only if `extend` is called at least once
// per half wrap period (2^(bits-1) ticks). Not thread-safe: use one instance per reader.
class counter_extender
{
public:
    explicit constexpr counter_extender(std::uint8_t bits) noexcept
        : m_mask(bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1U))
    {
    }

    [[nodiscard]] constexpr std::uint64_t extend(std::uint64_t raw) noexcept
    {
        raw &= m_mask;
        const std::uint64_t low = m_last & m_mask;
        if (raw < low)
        {
            m_last += (m_mask - low) + raw + 1U;
        }
        else
        {
            m_last += raw - low;
        }
        return m_last;
    }

private:
    std::uint64_t m_mask;
    std::uint64_t m_last = 0;
};

} // namespace clio
