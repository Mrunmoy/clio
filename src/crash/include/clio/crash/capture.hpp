// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Crash capture engine: turns an architecture-neutral fault_report into a crash record in the
// emergency store, prints it, and hands control to an application callback.
//
// Clio captures evidence only. Halting, resetting, killing a task or restarting is the
// application's decision, made in on_crash. Architecture adapters (cortex_m.hpp, armv7a.hpp,
// posix.hpp) fill a fault_report from hardware state and call handle_fault().
//
// Sequence in handle_fault() (fault context, no allocation, bounded):
//   1. per-core depth counter: depth 0 = primary fault, 1 = nested fault, >= 2 = give up
//   2. freeze the flight recorder (optional hook)
//   3. claim a slot (falls back to a stack buffer of k_fallback_record bytes when none is free)
//   4. write header, registers, fault status, fault addresses, time, context, build id, stack
//      bounds, flight-recorder id, note, then a bounded stack snapshot read via the allowlist
//   5. publish the slot, emit the text dump (and optionally hex), call on_crash
// A fault during steps 2-5 re-enters handle_fault() at depth 1: the record committed so far is
// sealed with a nested-fault TLV written into space reserved for it, published, and on_crash is
// called with nested = true. Nothing recurses past depth 1.
//
// Stack use: handle_fault() needs about 1 KiB including the fault_report and text formatter.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"
#include "clio/crash/memory.hpp"
#include "clio/crash/output.hpp"
#include "clio/crash/record.hpp"
#include "clio/crash/store.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

inline constexpr std::size_t k_max_registers = 40;
inline constexpr std::size_t k_max_status = 10;
inline constexpr std::size_t k_max_addresses = 2;
inline constexpr std::size_t k_fallback_record = 256;
inline constexpr std::size_t k_nested_reserve = k_tlv_header_size + 10;

struct fault_report
{
    arch_id arch = arch_id::unknown;
    fault_kind kind = fault_kind::unknown;
    std::uint8_t flags = 0; // flag:: bits known to the adapter (frame_valid, fpu_frame, ...)
    std::uint8_t core = 0;

    std::uint8_t reg_ids[k_max_registers]{};
    std::uint64_t reg_values[k_max_registers]{};
    std::uint8_t reg_count = 0;

    std::uint8_t status_ids[k_max_status]{};
    std::uint32_t status_values[k_max_status]{};
    std::uint8_t status_count = 0;

    std::uint64_t addresses[k_max_addresses]{};
    address_source address_sources[k_max_addresses]{};
    std::uint8_t address_count = 0;

    bool sp_valid = false;
    std::uint64_t sp = 0;             // pre-exception stack pointer of the faulting context
    std::uint64_t snapshot_start = 0; // first byte to snapshot (0 = no snapshot)
    std::uint64_t pc = 0;             // for the nested-fault TLV and the callback
    // Adapter-specific frame the callback may edit before a resume (cortex_m_entry*,
    // armv7a_entry*, ucontext_t*). Opaque to the engine.
    void* frame = nullptr;
    const char* note = nullptr; // optional NUL-terminated text, truncated to the space left

    void add_register(std::uint8_t id, std::uint64_t v) noexcept
    {
        if (reg_count < k_max_registers)
        {
            reg_ids[reg_count] = id;
            reg_values[reg_count++] = v;
        }
    }
    void add_status(std::uint8_t id, std::uint32_t v) noexcept
    {
        if (status_count < k_max_status)
        {
            status_ids[status_count] = id;
            status_values[status_count++] = v;
        }
    }
    void add_address(std::uint64_t a, address_source s) noexcept
    {
        if (address_count < k_max_addresses)
        {
            addresses[address_count] = a;
            address_sources[address_count++] = s;
        }
    }
};

struct crash_event
{
    const fault_report* report = nullptr;
    bytes_view record;    // sealed record (slot or fallback buffer)
    std::size_t slot = 0; // valid when store_status == ok
    status store_status = status::not_found;
    bool nested = false;
};

struct capture_config
{
    emergency_store* store = nullptr; // optional; without it records live in a stack buffer
    region_list regions;              // memory the engine may read (frames, snapshots)
    std::uint32_t max_snapshot = 256; // bytes

    emergency_output output; // optional
    bool print_hex = false;  // also emit the binary record as hex

    clock_source clock; // optional; must be readable in fault context
    std::uint64_t boot_id = 0;
    context_source context; // optional; context_id / core_id
    bytes_view build_id;    // optional, <= 32 bytes used

    // Optional OS hooks; all are called in fault context and must not block.
    void* os_ctx = nullptr;
    // Stack of the faulting context: lowest address `base`, one past the highest `limit`. When
    // absent, the allowlist region holding SP is used.
    bool (*stack_bounds)(void* os_ctx, std::uint8_t core, std::uint64_t sp, std::uint64_t& base,
                         std::uint64_t& limit) noexcept = nullptr;
    // Writes up to `cap` bytes of the context name, returns the length.
    std::size_t (*context_name)(void* os_ctx, std::uint32_t id, char* dst,
                                std::size_t cap) noexcept = nullptr;

    // Freezes a flight recorder and returns its snapshot id (no dependency on that module).
    std::uint32_t (*freeze_flight_recorder)(void* ctx) noexcept = nullptr;
    void* flight_recorder_ctx = nullptr;

    // Application policy. Return true to resume the faulting context (only meaningful when the
    // callback repaired report->frame); false lets the adapter halt. Called at most once per
    // fault and once more for a nested fault.
    bool (*on_crash)(void* ctx, const crash_event& ev) noexcept = nullptr;
    void* on_crash_ctx = nullptr;
};

// Installs the configuration used by handle_fault(); nullptr uninstalls. Resets per-core state.
// Call from task context before faults can occur. The object must outlive its installation.
void install(const capture_config* cfg) noexcept;
[[nodiscard]] const capture_config* installed() noexcept;

// Captures one fault. Returns the on_crash verdict (false when nothing is installed, crash
// capture is compiled out, or the fault is nested twice). Fault/ISR/signal-handler safe.
bool handle_fault(fault_report& report) noexcept;

// True while handle_fault() runs on `core` (the SMP-safe replacement for Elysium's
// fault_handler_is_active()).
[[nodiscard]] bool capture_active(std::uint8_t core) noexcept;

} // namespace clio::crash
