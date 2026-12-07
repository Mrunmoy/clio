// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/output.hpp"

#include "clio/crash/decode.hpp"
#include "clio/crash/record.hpp"

#include <cstring>

namespace clio::crash
{

namespace
{
constexpr std::uint32_t k_end_reserve = 32;

class emitter
{
public:
    explicit emitter(const emergency_output& o) noexcept
        : m_out(o)
        , m_limit(o.budget > k_end_reserve ? o.budget - k_end_reserve : 0)
    {
    }

    void ch(char c, bool force = false) noexcept
    {
        if (force || m_used < m_limit)
        {
            m_out.put_char(m_out.ctx, c);
            ++m_used;
        }
    }
    void str(const char* s, bool force = false) noexcept
    {
        for (; *s != '\0'; ++s)
        {
            ch(*s, force);
        }
    }
    // Printable ASCII only; anything else becomes '.'.
    void text(bytes_view b) noexcept
    {
        for (std::size_t i = 0; i < b.size; ++i)
        {
            const std::uint8_t c = b.data[i];
            ch(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
        }
    }
    void hex(std::uint64_t v, unsigned digits) noexcept
    {
        constexpr char k_digits[] = "0123456789ABCDEF";
        for (unsigned i = digits; i > 0; --i)
        {
            ch(k_digits[(v >> (4U * (i - 1U))) & 0xFU]);
        }
    }
    void dec(std::uint64_t v) noexcept
    {
        char buf[20];
        unsigned n = 0;
        do
        {
            buf[n++] = static_cast<char>('0' + v % 10U);
            v /= 10U;
        } while (v != 0 && n < sizeof buf);
        while (n > 0)
        {
            ch(buf[--n]);
        }
    }
    void padded(const char* s, unsigned width) noexcept
    {
        unsigned n = 0;
        for (; s[n] != '\0'; ++n)
        {
            ch(s[n]);
        }
        for (; n < width; ++n)
        {
            ch(' ');
        }
    }
    void nl(bool force = false) noexcept
    {
        str("\r\n", force);
    }
    void finish() noexcept
    {
        if (m_out.flush != nullptr)
        {
            m_out.flush(m_out.ctx);
        }
    }
    [[nodiscard]] std::size_t used() const noexcept
    {
        return m_used;
    }

private:
    const emergency_output& m_out;
    std::uint32_t m_limit;
    std::uint32_t m_used = 0;
};

// Collects the single-valued sections in one pass.
struct summary final : record_visitor
{
    record_header h;
    bool have_context = false;
    std::uint32_t context_id = 0;
    bytes_view context_name;
    std::uint64_t addr[4]{};
    address_source addr_src[4]{};
    unsigned addr_count = 0;
    bool have_bounds = false;
    std::uint64_t base = 0, limit = 0, sp = 0;
    bool have_snapshot = false;
    std::uint64_t snap_start = 0;
    bytes_view snap;
    bool have_nested = false;
    std::uint8_t nested_depth = 0;
    fault_kind nested_kind = fault_kind::unknown;
    std::uint64_t nested_pc = 0;
    bool have_fr = false;
    std::uint32_t fr_id = 0;
    bytes_view note;
    bool have_time = false;
    std::uint64_t boot_id = 0, ticks = 0;
    std::uint8_t domain = 0;
    bytes_view build_id;
    bool have_exc_return = false;
    std::uint64_t exc_return = 0;
    std::uint32_t st[10]{};
    bool have_st[10]{};

    void on_header(const record_header& x) noexcept override
    {
        h = x;
    }
    void on_register(std::uint8_t id, std::uint64_t v) noexcept override
    {
        if (id == reg_m::exc_return && is_cortex_m())
        {
            have_exc_return = true;
            exc_return = v;
        }
    }
    void on_fault_status(std::uint8_t id, std::uint32_t v) noexcept override
    {
        if (id < 10)
        {
            st[id] = v;
            have_st[id] = true;
        }
    }
    void on_context(std::uint32_t id, bytes_view name) noexcept override
    {
        have_context = true;
        context_id = id;
        context_name = name;
    }
    void on_fault_address(std::uint64_t a, address_source s) noexcept override
    {
        if (addr_count < 4)
        {
            addr[addr_count] = a;
            addr_src[addr_count++] = s;
        }
    }
    void on_stack_bounds(std::uint64_t b, std::uint64_t l, std::uint64_t s) noexcept override
    {
        have_bounds = true;
        base = b;
        limit = l;
        sp = s;
    }
    void on_stack_snapshot(std::uint64_t start, bytes_view b) noexcept override
    {
        have_snapshot = true;
        snap_start = start;
        snap = b;
    }
    void on_nested(std::uint8_t d, fault_kind k, std::uint64_t pc) noexcept override
    {
        have_nested = true;
        nested_depth = d;
        nested_kind = k;
        nested_pc = pc;
    }
    void on_flight_recorder(std::uint32_t id) noexcept override
    {
        have_fr = true;
        fr_id = id;
    }
    void on_note(bytes_view b) noexcept override
    {
        note = b;
    }
    void on_time(std::uint64_t b, std::uint64_t t, std::uint8_t d) noexcept override
    {
        have_time = true;
        boot_id = b;
        ticks = t;
        domain = d;
    }
    void on_build_id(bytes_view b) noexcept override
    {
        build_id = b;
    }
    [[nodiscard]] bool is_cortex_m() const noexcept
    {
        return h.arch == arch_id::armv6m || h.arch == arch_id::armv7m || h.arch == arch_id::armv7em;
    }
};

struct register_printer final : record_visitor
{
    emitter& e;
    arch_id arch;
    unsigned digits;
    register_printer(emitter& em, arch_id a) noexcept
        : e(em)
        , arch(a)
        , digits(is_64bit(a) ? 16U : 8U)
    {
    }
    void on_register(std::uint8_t id, std::uint64_t v) noexcept override
    {
        const bool m =
            arch == arch_id::armv6m || arch == arch_id::armv7m || arch == arch_id::armv7em;
        if (m && id == reg_m::exc_return)
        {
            return; // printed last, as Elysium does
        }
        e.str("  ");
        const char* n = register_name(arch, id);
        if (n != nullptr)
        {
            e.padded(n, 4);
        }
        else
        {
            e.str("REG");
            e.dec(id);
        }
        e.str(": ");
        e.hex(v, digits);
        e.nl();
    }
    void on_fault_status(std::uint8_t, std::uint32_t) noexcept override {}
};

struct status_printer final : record_visitor
{
    emitter& e;
    arch_id arch;
    status_printer(emitter& em, arch_id a) noexcept
        : e(em)
        , arch(a)
    {
    }
    void on_fault_status(std::uint8_t id, std::uint32_t v) noexcept override
    {
        e.str("  ");
        const char* n = status_name(arch, id);
        if (n != nullptr)
        {
            e.padded(n, 5);
        }
        else
        {
            e.str("ID");
            e.dec(id);
        }
        e.str(": ");
        e.hex(v, 8);
        e.nl();
    }
};

void decode_bits(emitter& e, bit_table t, std::uint32_t v, const summary& s) noexcept
{
    for (std::size_t i = 0; i < t.count; ++i)
    {
        const bit_name& b = t.items[i];
        if ((v & (1U << b.bit)) == 0)
        {
            continue;
        }
        e.str("  -> ");
        e.str(b.name);
        e.str(": ");
        if (t.items == cfsr_bits(s.h.arch).items && (1U << b.bit) == cfsr::mmarvalid)
        {
            e.str("MMFAR = ");
            e.hex(s.st[fsr_m::mmfar], 8);
        }
        else if (t.items == cfsr_bits(s.h.arch).items && (1U << b.bit) == cfsr::bfarvalid)
        {
            e.str("BFAR = ");
            e.hex(s.st[fsr_m::bfar], 8);
        }
        else
        {
            e.str(b.text);
        }
        e.nl();
    }
}

void decode_section(emitter& e, const summary& s) noexcept
{
    if (s.is_cortex_m())
    {
        if (s.have_st[fsr_m::hfsr])
        {
            decode_bits(e, hfsr_bits(), s.st[fsr_m::hfsr], s);
        }
        if (s.have_st[fsr_m::cfsr])
        {
            decode_bits(e, cfsr_bits(s.h.arch), s.st[fsr_m::cfsr], s);
        }
        if (s.have_st[fsr_m::abfsr])
        {
            const std::uint32_t abfsr = s.st[fsr_m::abfsr];
            decode_bits(e, abfsr_bits(), abfsr, s);
            if ((abfsr & (1U << 3U)) != 0)
            {
                const char* axim = abfsr_aximtype_text(abfsr);
                if (axim != nullptr)
                {
                    e.str("  -> AXIMTYPE: ");
                    e.str(axim);
                    e.nl();
                }
            }
        }
        return;
    }
    if (s.h.arch == arch_id::armv7a)
    {
        const bool data = s.h.kind == fault_kind::data_abort;
        if (s.h.kind == fault_kind::undefined_instruction)
        {
            e.str("  -> Undefined instruction at PC");
            e.nl();
            return;
        }
        if (!data && s.h.kind != fault_kind::prefetch_abort)
        {
            return;
        }
        const std::uint8_t idx = data ? fsr_a::dfsr : fsr_a::ifsr;
        const std::uint32_t fsr = s.st[idx];
        const std::uint8_t fs = armv7a_fault_status(fsr);
        const char* t = armv7a_fault_status_text(fs, data);
        e.str(data ? "  -> DFSR: " : "  -> IFSR: ");
        if (t != nullptr)
        {
            e.str(t);
        }
        else
        {
            e.str("Status code ");
            e.hex(fs, 2);
        }
        if (data)
        {
            e.str((fsr & (1U << 11U)) != 0 ? " (write)" : " (read)");
        }
        e.nl();
        e.str(data ? "  -> DFAR: " : "  -> IFAR: ");
        e.hex(s.st[data ? fsr_a::dfar : fsr_a::ifar], 8);
        if (!armv7a_far_valid(fs, data))
        {
            e.str(" (not valid for this status)");
        }
        e.nl();
        return;
    }
    if (s.h.kind == fault_kind::posix_signal && s.have_st[fsr_posix::signo])
    {
        e.str("  -> ");
        const char* n = signal_name(s.st[fsr_posix::signo]);
        if (n != nullptr)
        {
            e.str(n);
        }
        else
        {
            e.str("signal ");
            e.dec(s.st[fsr_posix::signo]);
        }
        e.str(" code=");
        e.dec(s.st[fsr_posix::code]);
        e.nl();
    }
}

void snapshot_section(emitter& e, const summary& s, unsigned digits) noexcept
{
    e.str("Stack snapshot: start=");
    e.hex(s.snap_start, digits);
    e.str(" bytes=");
    e.dec(s.snap.size);
    e.nl();
    for (std::size_t off = 0; off < s.snap.size; off += 16)
    {
        e.str("  ");
        e.hex(s.snap_start + off, digits);
        e.str(":");
        for (std::size_t w = off; w < off + 16 && w < s.snap.size; w += 4)
        {
            e.ch(' ');
            if (w + 4 <= s.snap.size)
            {
                const std::uint8_t* p = s.snap.data + w;
                e.hex(static_cast<std::uint32_t>(p[0] | (p[1] << 8U) | (p[2] << 16U)) |
                          (static_cast<std::uint32_t>(p[3]) << 24U),
                      8);
            }
            else
            {
                for (std::size_t b = w; b < s.snap.size; ++b)
                {
                    e.hex(s.snap.data[b], 2);
                }
            }
        }
        e.nl();
    }
}

void flags_text(emitter& e, std::uint8_t f) noexcept
{
    constexpr const char* names[8] = {"frame_valid",        "fpu_frame",        "nested",
                                      "stack_overflow",     "sp_in_bounds",     "timestamp_valid",
                                      "snapshot_truncated", "registers_partial"};
    bool first = true;
    for (unsigned i = 0; i < 8; ++i)
    {
        if ((f & (1U << i)) != 0)
        {
            e.str(first ? " (" : ",");
            e.str(names[i]);
            first = false;
        }
    }
    if (!first)
    {
        e.ch(')');
    }
}
void walk_validated_registers(bytes_view record, std::uint16_t length,
                              register_printer& rp) noexcept
{
    const std::size_t end = static_cast<std::size_t>(length) - k_crc_size;
    std::size_t pos = k_header_size;
    while (pos + k_tlv_header_size <= end)
    {
        const std::uint8_t type = record.data[pos];
        const std::uint16_t len = static_cast<std::uint16_t>(
            record.data[pos + 1] | (static_cast<std::uint16_t>(record.data[pos + 2]) << 8U));
        pos += k_tlv_header_size;
        if (type == static_cast<std::uint8_t>(tlv::registers))
        {
            const std::uint8_t* v = record.data + pos;
            for (std::size_t i = 0; i + 9 <= len; i += 9)
            {
                std::uint32_t lo = 0;
                std::uint32_t hi = 0;
                std::memcpy(&lo, v + i + 1, sizeof(lo));
                std::memcpy(&hi, v + i + 5, sizeof(hi));
                const std::uint64_t val =
                    static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32U);
                rp.on_register(v[i], val);
            }
        }
        pos += len;
    }
}

void walk_validated_status(bytes_view record, std::uint16_t length, status_printer& sp) noexcept
{
    const std::size_t end = static_cast<std::size_t>(length) - k_crc_size;
    std::size_t pos = k_header_size;
    while (pos + k_tlv_header_size <= end)
    {
        const std::uint8_t type = record.data[pos];
        const std::uint16_t len = static_cast<std::uint16_t>(
            record.data[pos + 1] | (static_cast<std::uint16_t>(record.data[pos + 2]) << 8U));
        pos += k_tlv_header_size;
        if (type == static_cast<std::uint8_t>(tlv::fault_status))
        {
            const std::uint8_t* v = record.data + pos;
            for (std::size_t i = 0; i + 5 <= len; i += 5)
            {
                std::uint32_t val = 0;
                std::memcpy(&val, v + i + 1, sizeof(val));
                sp.on_fault_status(v[i], val);
            }
        }
        pos += len;
    }
}
} // namespace

std::size_t write_text(bytes_view record, const emergency_output& out) noexcept
{
    if (!out.valid())
    {
        return 0;
    }
    emitter e(out);
    e.nl();
    e.str("=== CRASH DUMP BEGIN ===");
    e.nl();
    summary s;
    if (parse(record, s) != status::ok)
    {
        e.str("Record: corrupt");
        e.nl();
    }
    else
    {
        const unsigned digits = is_64bit(s.h.arch) ? 16U : 8U;
        e.str("Fault: ");
        e.str(fault_kind_name(s.h.kind));
        e.nl();
        e.str("Record: arch=");
        e.str(arch_name(s.h.arch));
        e.str(" core=");
        e.dec(s.h.core);
        e.str(" seq=");
        e.dec(s.h.sequence);
        e.str(" flags=");
        e.hex(s.h.flags, 2);
        flags_text(e, s.h.flags);
        e.nl();
        e.str("Thread: ");
        if (s.have_context)
        {
            e.text(s.context_name.size != 0 ? s.context_name : bytes_view{});
            e.str(s.context_name.size != 0 ? " (id=" : "(id=");
            e.dec(s.context_id);
            e.ch(')');
        }
        else
        {
            e.str("(none)");
        }
        e.nl();
        e.str("Registers:");
        e.nl();
        register_printer rp(e, s.h.arch);
        walk_validated_registers(record, s.h.length, rp);
        e.str("Fault Status:");
        e.nl();
        status_printer sp(e, s.h.arch);
        walk_validated_status(record, s.h.length, sp);
        e.str("Decoded:");
        e.nl();
        decode_section(e, s);
        for (unsigned i = 0; i < s.addr_count; ++i)
        {
            e.str("Fault address: ");
            e.hex(s.addr[i], digits);
            e.str(" (");
            e.str(address_source_name(s.addr_src[i]));
            e.ch(')');
            e.nl();
        }
        if (s.have_bounds)
        {
            e.str("Stack: base=");
            e.hex(s.base, digits);
            e.str(" limit=");
            e.hex(s.limit, digits);
            e.str(" sp=");
            e.hex(s.sp, digits);
            e.nl();
        }
        if (s.have_nested)
        {
            e.str("Nested fault: depth=");
            e.dec(s.nested_depth);
            e.str(" kind=");
            e.str(fault_kind_name(s.nested_kind));
            e.str(" pc=");
            e.hex(s.nested_pc, digits);
            e.nl();
        }
        if (s.have_fr)
        {
            e.str("Flight recorder: frozen id=");
            e.dec(s.fr_id);
            e.nl();
        }
        if (s.note.size != 0)
        {
            e.str("Note: ");
            e.text(s.note);
            e.nl();
        }
        if (s.have_time)
        {
            e.str("Time: boot=");
            e.hex(s.boot_id, 16);
            e.str(" ticks=");
            e.dec(s.ticks);
            e.str(" domain=");
            e.dec(s.domain);
            e.nl();
        }
        if (s.build_id.size != 0)
        {
            e.str("Build ID: ");
            for (std::size_t i = 0; i < s.build_id.size; ++i)
            {
                e.hex(s.build_id.data[i], 2);
            }
            e.nl();
        }
        if (s.have_snapshot)
        {
            snapshot_section(e, s, digits);
        }
        if (s.have_exc_return)
        {
            e.str("EXC_RETURN: ");
            e.hex(s.exc_return, 8);
            e.nl();
        }
    }
    e.str("=== CRASH DUMP END ===", true);
    e.nl(true);
    e.finish();
    return e.used();
}

std::size_t write_hex(bytes_view record, const emergency_output& out) noexcept
{
    if (!out.valid())
    {
        return 0;
    }
    emitter e(out);
    e.str("=== CRASH RECORD BEGIN ===");
    e.nl();
    for (std::size_t i = 0; record.data != nullptr && i < record.size; ++i)
    {
        e.hex(record.data[i], 2);
        if (i % 32U == 31U || i + 1 == record.size)
        {
            e.nl();
        }
    }
    e.str("=== CRASH RECORD END ===", true);
    e.nl(true);
    e.finish();
    return e.used();
}

} // namespace clio::crash
