// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Frame decoding (COBS + CRC), record parsing and the argument walker over arbitrary bytes.
// Every input is also wrapped as a valid frame so the parser behind the CRC is reached.

#include "clio/core/wire.hpp"

#include <cstring>

namespace
{
void walk(clio::bytes_view rec)
{
    clio::wire::parsed_record pr{};
    if (clio::wire::parse_record(rec, pr) != clio::status::ok)
    {
        return;
    }
    if (pr.record_size > rec.size || pr.args.size > rec.size)
    {
        __builtin_trap();
    }
    clio::wire::reader r(pr.args.data, pr.args.size);
    clio::wire::arg_value v{};
    for (unsigned i = 0; i < 64 && clio::wire::read_arg(r, v) == clio::status::ok; ++i)
    {
        if (v.b.size > rec.size)
        {
            __builtin_trap();
        }
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    static std::uint8_t out[8192];
    static std::uint8_t frame[8192 + 64];
    clio::status st{};
    const std::size_t n = clio::wire::unframe_record({data, size}, out, sizeof(out), st);
    if (n > sizeof(out))
    {
        __builtin_trap();
    }
    if (n != 0)
    {
        walk({out, n});
    }
    (void)clio::wire::cobs_decode(data, size, out, sizeof(out));
    walk({data, size});

    if (size >= clio::wire::k_header_size && size <= 4096) // unframe rejects shorter records
    {
        const std::size_t f = clio::wire::frame_record({data, size}, frame, sizeof(frame));
        if (f < 2 || frame[f - 1] != 0)
        {
            __builtin_trap();
        }
        const std::size_t back = clio::wire::unframe_record({frame, f - 1}, out, sizeof(out), st);
        if (back != size || std::memcmp(out, data, size) != 0)
        {
            __builtin_trap(); // round trip must be exact
        }
    }
    return 0;
}
