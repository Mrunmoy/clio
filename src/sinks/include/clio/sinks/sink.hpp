// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Sink interface. Normative description: docs/SINKS.md.
//
// A sink receives parsed records from a dispatcher (or directly from application code). Record
// ownership: `raw` and every view inside `rec` point into memory owned by the producer of the
// call (the ring slot during dispatcher::drain). They are valid only for the duration of
// consume(); a sink that keeps anything must copy it before returning.
//
// Context: consume(), poll() and flush() run in the single consumer context that drains the
// ring (task context; never ISR unless the whole dispatcher is driven from one ISR). Filter
// setters and stats() are atomic and may be called from any context including ISRs.

#pragma once

#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"

#include <atomic>
#include <cstdint>

namespace clio::sinks
{

struct sink_stats
{
    std::uint32_t accepted = 0; // consume() returned ok / truncated
    std::uint32_t filtered = 0; // rejected by level or kind filter (intentional, not loss)
    std::uint32_t dropped = 0;  // lost for lack of space or availability (loss)
    std::uint32_t failed = 0;   // lost because of an encoding or transport error (loss)
};

[[nodiscard]] constexpr std::uint32_t kind_bit(wire::kind k) noexcept
{
    return 1U << static_cast<std::uint32_t>(k);
}

// Every kind defined by format version 1 (bits 1..9).
inline constexpr std::uint32_t k_all_kinds = 0x3FEU;

// The level filter only applies to kinds whose level is a severity chosen by the application.
[[nodiscard]] constexpr bool kind_has_severity(wire::kind k) noexcept
{
    return k == wire::kind::log || k == wire::kind::event || k == wire::kind::text;
}

class sink
{
public:
    sink(const sink&) = delete;
    sink& operator=(const sink&) = delete;

    // Takes one record. Return ok/truncated when accepted, no_space/would_block/busy when the
    // record was dropped for lack of room, disabled when the sink chose not to take it, any
    // other status when it failed. Must not block and must not retain `rec` or `raw`.
    virtual status consume(const wire::parsed_record& rec, bytes_view raw) noexcept = 0;

    // Asynchronous progress (e.g. moving staged bytes to a transport). Called by the dispatcher
    // on every drain; may also be called by the application from the consumer context.
    virtual status poll() noexcept
    {
        return status::ok;
    }

    // Pushes everything staged as far as the backend currently allows. Returns would_block if
    // bytes remain staged. Never waits.
    virtual status flush() noexcept
    {
        return status::ok;
    }

    void set_min_level(level l) noexcept
    {
        m_min_level.store(static_cast<std::uint8_t>(l), std::memory_order_relaxed);
    }
    [[nodiscard]] level min_level() const noexcept
    {
        return static_cast<level>(m_min_level.load(std::memory_order_relaxed));
    }

    // Bit mask of kind_bit() values this sink takes. Default: every kind.
    void set_kind_mask(std::uint32_t mask) noexcept
    {
        m_kind_mask.store(mask, std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t kind_mask() const noexcept
    {
        return m_kind_mask.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool wants(const wire::header& h) const noexcept
    {
        if ((kind_mask() & kind_bit(h.k)) == 0)
        {
            return false;
        }
        return !kind_has_severity(h.k) || h.lvl >= m_min_level.load(std::memory_order_relaxed);
    }

    // Applies the filters, calls consume() and updates the statistics. Returns the status of
    // consume(), or disabled when filtered.
    status offer(const wire::parsed_record& rec, bytes_view raw) noexcept;

    [[nodiscard]] sink_stats stats() const noexcept
    {
        return {
            m_accepted.load(std::memory_order_relaxed), m_filtered.load(std::memory_order_relaxed),
            m_dropped.load(std::memory_order_relaxed), m_failed.load(std::memory_order_relaxed)};
    }

protected:
    sink() noexcept = default;
    ~sink() = default;

    // For losses a sink detects after consume() returned (e.g. staged bytes discarded on a
    // reconnect).
    void count_dropped(std::uint32_t n = 1) noexcept
    {
        saturating_increment(m_dropped, n);
    }
    void count_failed(std::uint32_t n = 1) noexcept
    {
        saturating_increment(m_failed, n);
    }

private:
    std::atomic<std::uint8_t> m_min_level{0};
    std::atomic<std::uint32_t> m_kind_mask{k_all_kinds};
    std::atomic<std::uint32_t> m_accepted{0};
    std::atomic<std::uint32_t> m_filtered{0};
    std::atomic<std::uint32_t> m_dropped{0};
    std::atomic<std::uint32_t> m_failed{0};
};

// Classification used by offer() and by the dispatcher.
enum class outcome : std::uint8_t
{
    accepted,
    filtered,
    dropped,
    failed,
};

[[nodiscard]] constexpr outcome classify(status s) noexcept
{
    switch (s)
    {
        case status::ok:
        case status::truncated: return outcome::accepted;
        case status::disabled: return outcome::filtered;
        case status::no_space:
        case status::would_block:
        case status::busy:
        case status::detached: return outcome::dropped;
        default: return outcome::failed;
    }
}

} // namespace clio::sinks
