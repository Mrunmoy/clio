// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Caller-driven record dispatcher: drains a clio::buffer::mpsc_ring into up to CLIO_MAX_SINKS
// sinks. It owns no thread; the application calls drain() from one consumer context.
//
// Semantics (docs/SINKS.md):
// - Each committed record is parsed once, offered once to every attached sink (in slot order),
//   then popped. The ring owns the record bytes until pop; sinks copy what they keep.
// - A sink never blocks the producer or other sinks: sinks are non-blocking by contract, and a
//   sink that cannot take a record reports it dropped.
// - With no sink attached, drain() still pops. Such records are counted as undelivered and
//   reported in loss records; they are never counted as delivered.
// - Malformed records (wire::parse_record failure) are popped and counted as corrupt.
// - attach()/detach() may be called from any thread concurrently with drain(). Slots use atomic
//   states: detach() returns busy while drain() is inside that sink; once detach() returns ok
//   the dispatcher makes no further call into the sink, so it may be destroyed.
//
// Context: drain(), poll(), flush() and emit_loss_now(): the single consumer context.
// attach(), detach(), stats(), loss(): any context (lock-free, bounded loops). None allocates.

#pragma once

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"
#include "clio/sinks/sink.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clio::sinks
{

// Loss counter ids from docs/EVENT_FORMAT.md section "Loss record".
enum class loss_counter : std::uint8_t
{
    ring_no_space = 1,
    ring_too_large = 2,
    logger_dropped = 3,
    truncated = 4,
    sink_dropped = 5,
    sink_failed = 6,
    ring_aborted = 7,
    ring_abandoned = 8,
};

struct loss_snapshot
{
    static constexpr std::size_t k_count = 9; // index = counter id; index 0 unused
    std::uint32_t value[k_count]{};

    [[nodiscard]] std::uint32_t& operator[](loss_counter c) noexcept
    {
        return value[static_cast<std::size_t>(c)];
    }
    [[nodiscard]] std::uint32_t operator[](loss_counter c) const noexcept
    {
        return value[static_cast<std::size_t>(c)];
    }
    [[nodiscard]] bool operator==(const loss_snapshot&) const noexcept = default;
};

struct dispatcher_config
{
    // Timestamps loss records and measures loss_interval. Optional.
    const clock_source* clock = nullptr;
    // Minimum spacing between two loss records: clock ticks when `clock` is set, otherwise
    // drain() calls. 0: a loss record follows every drain() in which a counter changed.
    std::uint64_t loss_interval = 0;
    bool emit_loss_records = true;
    // Sequence numbers for loss records, normally bound to log::logger::next_sequence so the
    // record joins the logger's stream. Without it loss records carry sequence 0.
    std::uint32_t (*next_sequence)(void* ctx) noexcept = nullptr;
    void* sequence_ctx = nullptr;
    // Adds counters the dispatcher cannot see (logger_dropped, truncated). Optional; must be
    // callable from the consumer context.
    void (*collect_loss)(void* ctx, loss_snapshot& io) noexcept = nullptr;
    void* collect_ctx = nullptr;
};

struct dispatcher_stats
{
    std::uint32_t drained = 0;     // records popped from the ring
    std::uint32_t delivered = 0;   // records accepted by at least one sink
    std::uint32_t undelivered = 0; // records popped while no sink was attached
    std::uint32_t corrupt = 0;     // records that failed to parse
    std::uint32_t loss_records = 0;
};

class dispatcher
{
public:
    dispatcher() noexcept = default;
    dispatcher(const dispatcher&) = delete;
    dispatcher& operator=(const dispatcher&) = delete;

    [[nodiscard]] status init(buffer::mpsc_ring& ring, const dispatcher_config& cfg = {}) noexcept;

    // no_space: table full; invalid_argument: already attached.
    [[nodiscard]] status attach(sink& s) noexcept;
    // ok: detached, no further callbacks; busy: drain() is inside the sink right now, retry;
    // detached: not attached.
    [[nodiscard]] status detach(sink& s) noexcept;
    [[nodiscard]] bool attached(const sink& s) const noexcept;

    // Processes at most max_records committed records. Returns the number popped.
    std::size_t drain(std::size_t max_records) noexcept;
    // poll() on every attached sink.
    void poll() noexcept;
    // flush() on every attached sink. Returns would_block if any sink still has bytes staged.
    status flush() noexcept;

    // Builds and offers a loss record now if any counter changed since the last one.
    status emit_loss_now() noexcept;

    [[nodiscard]] dispatcher_stats stats() const noexcept;
    [[nodiscard]] loss_snapshot loss() const noexcept;

private:
    // Slot word: bits 0..7 state, bits 8..31 attachment generation (prevents ABA between a
    // detach and a re-attach of the same slot).
    static constexpr std::uint32_t k_free = 0;
    static constexpr std::uint32_t k_claiming = 1;
    static constexpr std::uint32_t k_active = 2;
    static constexpr std::uint32_t k_in_use = 3;
    static constexpr std::uint32_t k_releasing = 4;
    static constexpr std::uint32_t k_state_mask = 0xFFU;

    struct slot
    {
        std::atomic<std::uint32_t> word{k_free};
        std::atomic<sink*> target{nullptr};
        // Last observed sink counters, used to accumulate monotonic loss totals.
        std::uint32_t seen_dropped = 0;
        std::uint32_t seen_failed = 0;
    };

    sink* enter(std::size_t i) noexcept;
    void leave(std::size_t i) noexcept;
    void account(slot& sl, const sink& s) noexcept;
    std::uint32_t offer_all(const wire::parsed_record& rec, bytes_view raw, bool& any) noexcept;
    void maybe_emit_loss() noexcept;
    [[nodiscard]] bool any_attached() const noexcept;
    status build_and_offer_loss(const loss_snapshot& snap) noexcept;

    buffer::mpsc_ring* m_ring = nullptr;
    dispatcher_config m_cfg{};
    slot m_slots[CLIO_MAX_SINKS];

    std::atomic<std::uint32_t> m_drained{0};
    std::atomic<std::uint32_t> m_delivered{0};
    std::atomic<std::uint32_t> m_undelivered{0};
    std::atomic<std::uint32_t> m_corrupt{0};
    std::atomic<std::uint32_t> m_loss_records{0};
    std::atomic<std::uint32_t> m_sink_dropped{0};
    std::atomic<std::uint32_t> m_sink_failed{0};

    loss_snapshot m_last_loss{};
    std::uint64_t m_last_loss_time = 0;
    std::uint64_t m_drains_since_loss = 0;
    bool m_loss_emitted_once = false;
};

} // namespace clio::sinks
