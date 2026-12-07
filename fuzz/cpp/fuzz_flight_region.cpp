// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Flight-recorder region recovery (parse_region + scan_records) over an arbitrary memory dump,
// as done after a reset or by the host tool on a raw RAM image.

#include "clio/flight_recorder/recorder.hpp"

#include <cstring>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    // Copy into an aligned buffer, as a real region is.
    std::vector<std::uint32_t> words((size + 3) / 4);
    if (size)
    {
        std::memcpy(words.data(), data, size);
    }
    const clio::bytes_view region{reinterpret_cast<const std::uint8_t*>(words.data()), size};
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
