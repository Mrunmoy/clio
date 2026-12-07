// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Token bucket over an injected clock (RFC 5424 section 8.11 / 8.12 recommend that senders limit
// their message rate). Tokens accrue at `rate` per second up to `burst`; each message takes one.
//
// Integer arithmetic only. Not thread-safe: use one instance per consumer context (the syslog
// sink calls it from consume()). The clock must have a known frequency; counters narrower than
// 64 bits are handled if try_acquire() runs at least once per half wrap period.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"

#include <cstdint>

namespace clio::syslog
{

class token_bucket
{
public:
    [[nodiscard]] status init(const clock_source* clock, std::uint32_t rate_per_second,
                              std::uint32_t burst) noexcept
    {
        if (clock == nullptr || !clock->valid() || clock->domain.frequency_hz == 0 ||
            rate_per_second == 0 || burst == 0)
        {
            return status::invalid_argument;
        }
        m_clock = clock;
        m_rate = rate_per_second;
        m_freq = clock->domain.frequency_hz;
        m_mask = (clock->domain.counter_bits == 0 || clock->domain.counter_bits >= 64)
                     ? ~std::uint64_t{0}
                     : (std::uint64_t{1} << clock->domain.counter_bits) - 1U;
        m_burst = burst;
        m_tokens = burst;
        m_acc = 0;
        m_last = clock->now() & m_mask;
        m_suppressed = 0;
        return status::ok;
    }

    // Takes n tokens if available. Returns false (and counts the message as suppressed) if not.
    bool try_acquire(std::uint32_t n = 1) noexcept
    {
        if (m_clock == nullptr)
        {
            return true;
        }
        refill();
        if (m_tokens < n)
        {
            ++m_suppressed;
            return false;
        }
        m_tokens -= n;
        return true;
    }

    [[nodiscard]] std::uint32_t suppressed() const noexcept
    {
        return m_suppressed;
    }
    // Whole tokens currently available.
    [[nodiscard]] std::uint64_t available() const noexcept
    {
        return m_tokens;
    }

private:
    void refill() noexcept
    {
        const std::uint64_t now = m_clock->now() & m_mask;
        const std::uint64_t elapsed = (now - m_last) & m_mask;
        m_last = now;
        // m_acc counts 1/freq parts of a token; m_acc < m_freq between calls.
        std::uint64_t add = 0;
        if (__builtin_mul_overflow(elapsed, m_rate, &add) ||
            __builtin_add_overflow(add, m_acc, &add))
        {
            m_tokens = m_burst;
            m_acc = 0;
            return;
        }
        const std::uint64_t whole = add / m_freq;
        m_acc = add % m_freq;
        if (whole >= m_burst - m_tokens)
        {
            m_tokens = m_burst;
            m_acc = 0;
        }
        else
        {
            m_tokens += whole;
        }
    }

    const clock_source* m_clock = nullptr;
    std::uint64_t m_rate = 0;
    std::uint64_t m_freq = 0;
    std::uint64_t m_mask = ~std::uint64_t{0};
    std::uint64_t m_burst = 0;
    std::uint64_t m_tokens = 0;
    std::uint64_t m_acc = 0;
    std::uint64_t m_last = 0;
    std::uint32_t m_suppressed = 0;
};

} // namespace clio::syslog
