// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Crash-record interop fixture for host/tests/test_cpp_interop.py.
//   crash_fixture write <out>     writes a record with clio::crash::record_writer
//   crash_fixture validate <in>   prints the clio::crash::validate() status as an integer

#include "clio/crash/record.hpp"

#include <cstdio>
#include <cstring>

using namespace clio;
using namespace clio::crash;

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        return 2;
    }
    static std::uint8_t buf[1024];
    if (std::strcmp(argv[1], "write") == 0)
    {
        record_writer w(mutable_bytes{buf, sizeof buf});
        record_header h;
        h.arch = arch_id::armv7em;
        h.kind = fault_kind::busfault;
        h.core = 1;
        h.sequence = 42;
        if (!w.begin(h))
        {
            return 3;
        }
        const std::uint8_t ids[] = {reg_m::pc, reg_m::lr, reg_m::sp, reg_m::xpsr};
        const std::uint64_t vals[] = {0x08000134, 0x08000201, 0x20000F00, 0x61000000};
        const std::uint8_t sids[] = {fsr_m::cfsr, fsr_m::bfar};
        const std::uint32_t svals[] = {0x8200, 0x40001000};
        const std::uint8_t bid[] = {1, 2, 3, 4, 5, 6, 7, 8};
        const char note[] = "interop";
        bool ok = w.add_registers(ids, vals, 4) && w.add_status(sids, svals, 2) &&
                  w.add(tlv::build_id, bid, sizeof bid) &&
                  w.add_fault_address(0x40001000, address_source::bfar) &&
                  w.add_nested(1, fault_kind::hardfault, 0x08000300) &&
                  w.add(tlv::note, note, sizeof note - 1);
        if (!ok)
        {
            return 4;
        }
        w.set_flags(flag::frame_valid | flag::nested);
        const bytes_view out = w.finish();
        std::FILE* f = std::fopen(argv[2], "wb");
        if (f == nullptr || out.data == nullptr)
        {
            return 5;
        }
        std::fwrite(out.data, 1, out.size, f);
        std::fclose(f);
        return 0;
    }
    std::FILE* f = std::fopen(argv[2], "rb");
    if (f == nullptr)
    {
        return 5;
    }
    const std::size_t n = std::fread(buf, 1, sizeof buf, f);
    std::fclose(f);
    std::printf("%d\n", static_cast<int>(validate(bytes_view{buf, n})));
    return 0;
}
