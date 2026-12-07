// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "layout.hpp"

#include <algorithm>
#include <cstring>

namespace clio::flight_recorder
{

using namespace detail;

namespace
{

enum class copy_check : std::uint8_t
{
    absent,
    invalid,
    valid
};

copy_check check_copy(const std::uint8_t* h, std::size_t region_size) noexcept
{
    if (ld32(h + h_magic) != k_magic)
    {
        return copy_check::absent;
    }
    if (ld32(h + h_crc) != wire::crc32(h, h_crc) || ld16(h + h_version) != k_layout_version ||
        ld16(h + h_copy_size) != k_header_copy_size)
    {
        return copy_check::invalid;
    }
    const std::uint32_t cap = ld32(h + h_capacity);
    if (cap < k_record_header_size + 4U || (cap % 4U) != 0 || cap > k_max_capacity ||
        cap > region_size - k_data_offset || h[h_build_id_len] > k_max_build_id ||
        h[h_policy] > static_cast<std::uint8_t>(policy::drop_newest))
    {
        return copy_check::invalid;
    }
    return copy_check::valid;
}

} // namespace

status parse_region(bytes_view region, region_info& out) noexcept
{
    out = region_info{};
    if (region.data == nullptr || region.size < k_data_offset + k_record_header_size + 4U)
    {
        return status::invalid_argument;
    }
    const std::uint8_t* a = region.data + k_primary_header_offset;
    const std::uint8_t* b = region.data + k_backup_header_offset;
    const copy_check ca = check_copy(a, region.size);
    const copy_check cb = check_copy(b, region.size);
    const std::uint8_t* h = nullptr;
    if (ca == copy_check::valid)
    {
        h = a;
    }
    else if (cb == copy_check::valid)
    {
        h = b;
        out.header_repaired = true;
    }
    else if (ca == copy_check::absent && cb == copy_check::absent)
    {
        return status::not_formatted;
    }
    else
    {
        return status::corrupt;
    }

    out.version = ld16(h + h_version);
    out.capacity = ld32(h + h_capacity);
    out.nonce = ld32(h + h_nonce);
    out.boot_id = ld64(h + h_boot_id);
    out.overflow = static_cast<policy>(h[h_policy]);
    out.trigger_level = h[h_trigger_level];
    out.post_trigger_records = ld32(h + h_post_trigger);
    out.build_id_len = h[h_build_id_len];
    std::memcpy(out.build_id, h + h_build_id, out.build_id_len);
    out.clock.id = h[h_clock_id];
    out.clock.kind = static_cast<clock_kind>(h[h_clock_kind]);
    out.clock.sync = static_cast<sync_state>(h[h_clock_sync]);
    out.clock.counter_bits = h[h_clock_bits];
    out.clock.frequency_hz = ld64(h + h_clock_freq);
    out.clock.uncertainty_ns = ld32(h + h_clock_uncertainty);
    out.control = read_control(region.data + k_control_offset);
    return status::ok;
}

status scan_records(bytes_view region, const region_info& info, record_ref* out, std::size_t max,
                    scan_summary& summary) noexcept
{
    summary = scan_summary{};
    if (region.data == nullptr || info.capacity == 0 ||
        region.size < k_data_offset + std::size_t{info.capacity} || (out == nullptr && max != 0))
    {
        return status::invalid_argument;
    }
    const std::uint8_t* data = region.data + k_data_offset;
    const std::uint32_t cap = info.capacity;
    bool overflow = false;

    // Every 4-byte offset is a candidate; a verified record is skipped as a whole so bytes in its
    // payload are never interpreted as headers. Bounded by capacity / 4 iterations.
    std::uint32_t off = 0;
    while (off + k_record_header_size <= cap)
    {
        const std::uint8_t* p = data + off;
        const std::uint32_t w0 = ld32(p + r_word0);
        const std::uint32_t seq = ld32(p + r_sequence);
        const std::uint32_t len = ld32(p + r_length);
        const auto state = static_cast<std::uint8_t>(w0 & 0xFFU);
        const bool plausible = (w0 >> 8U) == (seq & 0x00FFFFFFU) && len != 0 &&
                               len <= cap - off - k_record_header_size;
        if (!plausible)
        {
            off += 4U;
            continue;
        }
        if (state == k_state_reserved || state == k_state_aborted)
        {
            ++summary.uncommitted;
            off += 4U;
            continue;
        }
        if (state != k_state_committed)
        {
            off += 4U;
            continue;
        }
        std::uint32_t crc = wire::crc32(p + r_sequence, 8U, info.nonce);
        crc = wire::crc32(p + k_record_header_size, len, crc);
        if (crc != ld32(p + r_crc))
        {
            ++summary.corrupt;
            off += 4U;
            continue;
        }
        if (summary.records < max)
        {
            out[summary.records] = record_ref{off, seq, len};
        }
        else
        {
            overflow = true;
        }
        ++summary.records;
        off += record_footprint(len);
    }
    if (overflow)
    {
        return status::no_space;
    }

    // Order by sequence. Retained sequences span less than 2^31, so serial-number arithmetic
    // relative to the newest record is unambiguous.
    if (summary.records > 1)
    {
        std::uint32_t newest = out[0].sequence;
        for (std::size_t i = 1; i < summary.records; ++i)
        {
            if (static_cast<std::int32_t>(out[i].sequence - newest) > 0)
            {
                newest = out[i].sequence;
            }
        }
        std::sort(out, out + summary.records, [newest](const record_ref& x, const record_ref& y)
                  { return (newest - x.sequence) > (newest - y.sequence); });
    }
    return status::ok;
}

bytes_view record_payload(bytes_view region, const record_ref& ref) noexcept
{
    const std::size_t start = k_data_offset + std::size_t{ref.offset} + k_record_header_size;
    if (region.data == nullptr || start > region.size || ref.length > region.size - start)
    {
        return bytes_view{};
    }
    return bytes_view{region.data + start, ref.length};
}

} // namespace clio::flight_recorder
