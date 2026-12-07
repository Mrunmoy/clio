// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Flight-recorder region recovery (parse_region + scan_records) over an arbitrary memory dump,
// as done after a reset or by the host tool on a raw RAM image.

#include "clio/flight_recorder/recorder.hpp"

#include <cstring>
#include <vector>

namespace
{
// Structured mode: build a valid region from the input (policy, record sizes and payloads),
// then apply byte edits from the rest of the input, as memory corruption or a reset in the
// middle of a write would. Reaches the recovery paths that random bytes cannot.
std::size_t build_region(const std::uint8_t* data, std::size_t size, std::uint32_t* words,
                         std::size_t cap)
{
    if (size < 4)
    {
        return 0;
    }
    std::memset(words, 0, cap);
    clio::flight_recorder::recorder rec;
    clio::flight_recorder::config cfg{};
    cfg.overflow = (data[1] & 1U) ? clio::flight_recorder::policy::drop_newest
                                  : clio::flight_recorder::policy::overwrite_oldest;
    cfg.boot_id = data[2];
    const std::size_t region = 512U + (data[3] % 8U) * 128U;
    if (rec.format({reinterpret_cast<std::uint8_t*>(words), region}, cfg) != clio::status::ok)
    {
        return 0;
    }
    std::size_t i = 4;
    // Appends: length byte then payload, until a 0 length byte.
    while (i < size && data[i] != 0)
    {
        const std::size_t n = data[i++] % 48U + 1U;
        const std::size_t take = n < size - i ? n : size - i;
        (void)rec.append({data + i, take});
        i += take;
    }
    ++i;
    // Edits: (offset hi, offset lo, value) triples.
    auto* bytes = reinterpret_cast<std::uint8_t*>(words);
    for (; i + 2 < size; i += 3)
    {
        bytes[((static_cast<std::size_t>(data[i]) << 8U) | data[i + 1]) % region] = data[i + 2];
    }
    return region;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    // Copy into an aligned buffer, as a real region is.
    static std::uint32_t built[4096 / 4];
    std::vector<std::uint32_t> words((size + 3) / 4);
    clio::bytes_view region{};
    if (size > 0 && data[0] == 0xA5)
    {
        region = {reinterpret_cast<const std::uint8_t*>(built),
                  build_region(data, size, built, sizeof built)};
        if (region.size == 0)
        {
            return 0;
        }
        clio::flight_recorder::recorder again;
        (void)again.attach({reinterpret_cast<std::uint8_t*>(built), region.size});
    }
    else
    {
        if (size)
        {
            std::memcpy(words.data(), data, size);
        }
        region = {reinterpret_cast<const std::uint8_t*>(words.data()), size};
    }
    clio::flight_recorder::region_info info{};
    if (clio::flight_recorder::parse_region(region, info) != clio::status::ok)
    {
        return 0;
    }
    static clio::flight_recorder::record_ref refs[256];
    clio::flight_recorder::scan_summary sum{};
    (void)clio::flight_recorder::scan_records(region, info, refs, 256, sum);
    for (std::size_t i = 0; i < sum.records && i < 256; ++i)
    {
        const auto p = clio::flight_recorder::record_payload(region, refs[i]);
        if (p.size && (p.data < region.data || p.data + p.size > region.data + region.size))
        {
            __builtin_trap();
        }
    }
    return 0;
}
