// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Field offsets of the flight-recorder region (docs/FLIGHT_RECORDER.md). Private to the module.

#pragma once

#include "clio/flight_recorder/recorder.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::flight_recorder::detail
{

// Header copy (96 bytes, two copies at 0 and 96).
inline constexpr std::size_t h_magic = 0;
inline constexpr std::size_t h_version = 4;
inline constexpr std::size_t h_copy_size = 6;
inline constexpr std::size_t h_capacity = 8;
inline constexpr std::size_t h_nonce = 12;
inline constexpr std::size_t h_boot_id = 16;
inline constexpr std::size_t h_policy = 24;
inline constexpr std::size_t h_trigger_level = 25;
inline constexpr std::size_t h_build_id_len = 26;
inline constexpr std::size_t h_build_id = 28;
inline constexpr std::size_t h_clock_id = 60;
inline constexpr std::size_t h_clock_kind = 61;
inline constexpr std::size_t h_clock_sync = 62;
inline constexpr std::size_t h_clock_bits = 63;
inline constexpr std::size_t h_clock_freq = 64;
inline constexpr std::size_t h_clock_uncertainty = 72;
inline constexpr std::size_t h_post_trigger = 76;
inline constexpr std::size_t h_crc = 92;

// Control block (absolute offsets inside the region).
inline constexpr std::size_t c_head = 192;
inline constexpr std::size_t c_next_seq = 196;
inline constexpr std::size_t c_committed = 200;
inline constexpr std::size_t c_dropped = 204;
inline constexpr std::size_t c_failed = 208;
inline constexpr std::size_t c_trigger_word = 212;
inline constexpr std::size_t c_trigger_seq = 216;
inline constexpr std::size_t c_trigger_code = 220;
inline constexpr std::size_t c_post_remaining = 224;
inline constexpr std::size_t c_triggers = 228;
inline constexpr std::size_t c_freeze_seq = 232;

inline constexpr std::uint32_t k_head_frozen = 1U << 31U;
inline constexpr std::uint32_t k_head_inflight_shift = 24;
inline constexpr std::uint32_t k_head_inflight_mask = 0x7FU << 24U;
inline constexpr std::uint32_t k_head_offset_mask = 0x00FFFFFFU;

// Record header.
inline constexpr std::size_t r_word0 = 0; // state (bits 0..7) | sequence bits 0..23 (bits 8..31)
inline constexpr std::size_t r_sequence = 4;
inline constexpr std::size_t r_length = 8;
inline constexpr std::size_t r_crc = 12;

[[nodiscard]] constexpr std::uint32_t make_word0(std::uint8_t state, std::uint32_t seq) noexcept
{
    return std::uint32_t{state} | ((seq & 0x00FFFFFFU) << 8U);
}

inline void st16(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8U);
}
inline void st32(std::uint8_t* p, std::uint32_t v) noexcept
{
    for (unsigned i = 0; i < 4; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}
inline void st64(std::uint8_t* p, std::uint64_t v) noexcept
{
    for (unsigned i = 0; i < 8; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}
[[nodiscard]] inline std::uint16_t ld16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8U));
}
[[nodiscard]] inline std::uint32_t ld32(const std::uint8_t* p) noexcept
{
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8U) | (std::uint32_t{p[2]} << 16U) |
           (std::uint32_t{p[3]} << 24U);
}
[[nodiscard]] inline std::uint64_t ld64(const std::uint8_t* p) noexcept
{
    return std::uint64_t{ld32(p)} | (std::uint64_t{ld32(p + 4)} << 32U);
}

// Decodes the 48-byte control block from bytes (no atomics: used on snapshots and live regions
// alike). `ctl` points to the start of the control block (`region + k_control_offset`).
[[nodiscard]] inline stats read_control(const std::uint8_t* ctl) noexcept
{
    stats s{};
    const std::uint32_t head = ld32(ctl + (c_head - k_control_offset));
    const std::uint32_t tw = ld32(ctl + (c_trigger_word - k_control_offset));
    s.frozen = (head & k_head_frozen) != 0;
    s.in_flight = (head & k_head_inflight_mask) >> k_head_inflight_shift;
    s.reason = static_cast<trigger_reason>(tw & 0xFFU);
    s.trigger_level = static_cast<std::uint8_t>(tw >> 8U);
    s.freeze_cause = static_cast<trigger_reason>((tw >> 16U) & 0xFFU);
    s.trigger_sequence = ld32(ctl + (c_trigger_seq - k_control_offset));
    s.trigger_code = ld32(ctl + (c_trigger_code - k_control_offset));
    s.triggers = ld32(ctl + (c_triggers - k_control_offset));
    s.committed = ld32(ctl + (c_committed - k_control_offset));
    s.dropped = ld32(ctl + (c_dropped - k_control_offset));
    s.failed_commits = ld32(ctl + (c_failed - k_control_offset));
    s.next_sequence = ld32(ctl + (c_next_seq - k_control_offset));
    s.freeze_sequence = ld32(ctl + (c_freeze_seq - k_control_offset));
    return s;
}

} // namespace clio::flight_recorder::detail
