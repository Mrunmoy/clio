// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// libFuzzer target: parse() and write_text() over arbitrary bytes. Inputs are also re-sealed with
// a correct CRC so the fuzzer reaches the TLV walker instead of stopping at the checksum.

#include "clio/core/wire.hpp"
#include "clio/crash/output.hpp"
#include "clio/crash/record.hpp"

#include <cstring>

namespace
{
struct sink_visitor final : clio::crash::record_visitor
{
    std::size_t bytes = 0;
    void on_stack_snapshot(std::uint64_t, clio::bytes_view b) noexcept override
    {
        bytes += b.size;
    }
    void on_note(clio::bytes_view b) noexcept override
    {
        bytes += b.size;
    }
};

void discard(void*, char) noexcept {}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    sink_visitor v;
    (void)clio::crash::parse({data, size}, v);
    clio::crash::emergency_output out;
    out.put_char = &discard;
    clio::crash::write_text({data, size}, out);

    if (size >= clio::crash::k_min_record && size <= 4096)
    {
        static std::uint8_t buf[4096];
        std::memcpy(buf, data, size);
        buf[0] = 'C';
        buf[1] = 'L';
        buf[2] = 'C';
        buf[3] = 'R';
        buf[4] = 1;
        buf[8] = static_cast<std::uint8_t>(size);
        buf[9] = static_cast<std::uint8_t>(size >> 8U);
        const std::uint32_t crc = clio::wire::crc32(buf, size - 4);
        std::memcpy(buf + size - 4, &crc, 4);
        (void)clio::crash::parse({buf, size}, v);
        clio::crash::write_text({buf, size}, out);
    }
    return 0;
}
