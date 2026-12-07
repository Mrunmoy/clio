// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Emergency crash store in caller-provisioned retained memory.
//
// The caller places the region in memory that survives a warm reset and is not zeroed by startup
// (e.g. a NOLOAD `.noinit` output section, battery-backed SRAM, or on POSIX a shared mapping).
// The region is split into `cores * slots_per_core` fixed slots. Each slot holds a 20-byte header
// and one crash record:
//
//   u32 magic 'CLSL' | u32 state | u32 slot capacity | u32 record length | u32 record sequence |
//   record bytes
//
// Slot states move by compare-exchange (std::atomic_ref; PRIMASK-guarded load/store on ARMv6-M,
// which has no exclusive monitor), so two cores or a fault preempting task code cannot claim the
// same slot. A core only claims its own slots.
//
//   empty -> capturing -> captured -> persisted -> empty
//                    \-> (reset during capture) -> discarded at attach()
//
// Context safety: claim(), buffer(), publish(), next_sequence() are fault/ISR safe and lock-free.
// attach() runs once at boot before faults are handled. read(), mark_persisted(), clear() are
// task-context calls; they never block.

#pragma once

#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

enum class slot_state : std::uint32_t
{
    empty = 0x454D5054U,     // 'EMPT'
    capturing = 0x43415054U, // 'CAPT' (claimed; record incomplete)
    captured = 0x52454344U,  // 'RECD' (complete; not yet persisted elsewhere)
    persisted = 0x50455253U, // 'PERS' (copied out; may be reused)
};

struct store_config
{
    mutable_bytes retained;          // 4-byte aligned; contents preserved across resets
    std::uint8_t cores = 1;          // 1..k_max_cores
    std::uint8_t slots_per_core = 1; // >= 1
};

struct boot_scan
{
    std::uint16_t captured = 0;    // valid records waiting to be persisted
    std::uint16_t persisted = 0;   // valid records already persisted
    std::uint16_t interrupted = 0; // slots left in `capturing` by a reset; discarded
    std::uint16_t invalid = 0;     // unformatted, wrong layout or CRC mismatch; reformatted
};

class emergency_store
{
public:
    static constexpr std::size_t k_max_cores = 8;
    static constexpr std::size_t k_slot_header = 20;
    static constexpr std::uint32_t k_slot_magic = 0x4C534C43U; // "CLSL" little-endian

    // Lays out slots over the region and validates each one (magic, layout, state, record CRC).
    // Valid captured/persisted records are kept; anything else becomes empty. The next sequence
    // number continues after the highest retained one. Returns invalid_argument when the region
    // is misaligned or too small for one minimal record per slot.
    status attach(const store_config& cfg, boot_scan* scan = nullptr) noexcept;

    [[nodiscard]] bool attached() const noexcept
    {
        return m_base != nullptr;
    }
    [[nodiscard]] std::size_t slot_count() const noexcept
    {
        return m_slots;
    }
    [[nodiscard]] std::size_t slot_capacity() const noexcept
    {
        return m_capacity;
    }
    [[nodiscard]] std::uint8_t cores() const noexcept
    {
        return m_cores;
    }

    // Claims a slot of `core`: an empty slot first, then a persisted one (oldest sequence).
    // Captured-but-unpersisted records are never overwritten: returns no_space instead.
    status claim(std::uint8_t core, std::size_t& slot) noexcept;
    // Record area of a slot this caller claimed.
    [[nodiscard]] mutable_bytes buffer(std::size_t slot) noexcept;
    // Sets the record length and moves capturing -> captured. Re-publishing a captured slot (the
    // nested-fault path extends a published record) only updates the length.
    status publish(std::size_t slot, std::size_t length) noexcept;
    std::uint32_t next_sequence() noexcept;

    [[nodiscard]] slot_state state(std::size_t slot) const noexcept;
    // Validated record of a captured or persisted slot.
    status read(std::size_t slot, bytes_view& out) const noexcept;
    // captured -> persisted. busy if the slot changed state concurrently.
    status mark_persisted(std::size_t slot) noexcept;
    // captured/persisted -> empty. busy while a capture is in progress.
    status clear(std::size_t slot) noexcept;

private:
    [[nodiscard]] std::uint32_t* header(std::size_t slot) const noexcept;

    std::uint8_t* m_base = nullptr;
    std::size_t m_slots = 0;
    std::size_t m_stride = 0;
    std::size_t m_capacity = 0;
    std::uint8_t m_cores = 0;
    std::uint8_t m_per_core = 0;
    std::uint32_t m_sequence = 1;
};

} // namespace clio::crash
