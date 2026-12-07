// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/record.hpp"

#include "clio/core/wire.hpp"

#include <atomic>

namespace clio::crash
{

namespace
{
constexpr std::uint8_t k_magic[4] = {'C', 'L', 'C', 'R'};

void put16(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8U);
}

void put32(std::uint8_t* p, std::uint32_t v) noexcept
{
    for (unsigned i = 0; i < 4; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}

void put64(std::uint8_t* p, std::uint64_t v) noexcept
{
    for (unsigned i = 0; i < 8; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}

std::uint16_t get16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8U));
}

std::uint32_t get32(const std::uint8_t* p) noexcept
{
    std::uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        v |= static_cast<std::uint32_t>(p[i]) << (8U * i);
    }
    return v;
}

std::uint64_t get64(const std::uint8_t* p) noexcept
{
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        v |= static_cast<std::uint64_t>(p[i]) << (8U * i);
    }
    return v;
}

// Structural check of one TLV value for the known types.
bool tlv_length_ok(std::uint8_t type, std::size_t len) noexcept
{
    switch (static_cast<tlv>(type))
    {
        case tlv::registers: return len % 9U == 0;
        case tlv::fault_status: return len % 5U == 0;
        case tlv::build_id: return len <= k_max_build_id;
        case tlv::time: return len == 17;
        case tlv::context: return len >= 4 && len <= 4 + k_max_context_name;
        case tlv::stack_bounds: return len == 24;
        case tlv::stack_snapshot: return len >= 8;
        case tlv::fault_address: return len == 9;
        case tlv::nested_fault: return len == 10;
        case tlv::flight_recorder: return len == 4;
        default: return true;
    }
}

void deliver(std::uint8_t type, const std::uint8_t* v, std::size_t len,
             record_visitor& vis) noexcept
{
    switch (static_cast<tlv>(type))
    {
        case tlv::registers:
            for (std::size_t i = 0; i < len; i += 9)
            {
                vis.on_register(v[i], get64(v + i + 1));
            }
            break;
        case tlv::fault_status:
            for (std::size_t i = 0; i < len; i += 5)
            {
                vis.on_fault_status(v[i], get32(v + i + 1));
            }
            break;
        case tlv::build_id: vis.on_build_id({v, len}); break;
        case tlv::time: vis.on_time(get64(v), get64(v + 8), v[16]); break;
        case tlv::context: vis.on_context(get32(v), {v + 4, len - 4}); break;
        case tlv::stack_bounds: vis.on_stack_bounds(get64(v), get64(v + 8), get64(v + 16)); break;
        case tlv::stack_snapshot: vis.on_stack_snapshot(get64(v), {v + 8, len - 8}); break;
        case tlv::fault_address:
            vis.on_fault_address(get64(v), static_cast<address_source>(v[8]));
            break;
        case tlv::nested_fault:
            vis.on_nested(v[0], static_cast<fault_kind>(v[1]), get64(v + 2));
            break;
        case tlv::flight_recorder: vis.on_flight_recorder(get32(v)); break;
        case tlv::note: vis.on_note({v, len}); break;
        default: vis.on_unknown(type, {v, len}); break;
    }
}

} // namespace

std::uint8_t pc_register(arch_id a) noexcept
{
    switch (a)
    {
        case arch_id::armv6m:
        case arch_id::armv7m:
        case arch_id::armv7em:
        case arch_id::armv7a: return reg_m::pc;
        case arch_id::aarch64: return reg_a64::pc;
        case arch_id::x86_64: return reg_x64::rip;
        default: return 0xFF;
    }
}

std::uint8_t sp_register(arch_id a) noexcept
{
    switch (a)
    {
        case arch_id::armv6m:
        case arch_id::armv7m:
        case arch_id::armv7em:
        case arch_id::armv7a: return reg_m::sp;
        case arch_id::aarch64: return reg_a64::sp;
        case arch_id::x86_64: return reg_x64::rsp;
        default: return 0xFF;
    }
}

bool is_64bit(arch_id a) noexcept
{
    return a == arch_id::aarch64 || a == arch_id::x86_64 || a == arch_id::host;
}

record_writer::record_writer(mutable_bytes dst, std::size_t reserve) noexcept
{
    if (dst.data == nullptr || dst.size < k_min_record)
    {
        return;
    }
    m_dst = dst.data;
    m_cap = (dst.size > k_max_record ? k_max_record : dst.size) - k_crc_size;
    m_limit = reserve > m_cap - k_header_size ? k_header_size : m_cap - reserve;
}

bool record_writer::begin(const record_header& h) noexcept
{
    if (m_dst == nullptr)
    {
        return false;
    }
    m_dst[0] = k_magic[0];
    m_dst[1] = k_magic[1];
    m_dst[2] = k_magic[2];
    m_dst[3] = k_magic[3];
    m_dst[4] = k_version;
    m_dst[5] = static_cast<std::uint8_t>(h.arch);
    m_dst[6] = static_cast<std::uint8_t>(h.kind);
    m_dst[7] = h.flags;
    put16(m_dst + 8, 0);
    m_dst[10] = h.core;
    m_dst[11] = 0;
    put32(m_dst + 12, h.sequence);
    m_open = false;
    std::atomic_signal_fence(std::memory_order_release);
    m_pos = k_header_size;
    return true;
}

std::size_t record_writer::available() const noexcept
{
    if (!active() || m_pos + k_tlv_header_size > m_limit)
    {
        return 0;
    }
    const std::size_t room = m_limit - m_pos - k_tlv_header_size;
    return room > 0xFFFFU ? 0xFFFFU : room;
}

std::uint8_t* record_writer::open(tlv type, std::size_t len) noexcept
{
    if (!active() || len > available())
    {
        m_open = false;
        return nullptr;
    }
    std::uint8_t* p = m_dst + m_pos;
    p[0] = static_cast<std::uint8_t>(type);
    put16(p + 1, static_cast<std::uint16_t>(len));
    m_open_len = len;
    m_open = true;
    return p + k_tlv_header_size;
}

void record_writer::commit() noexcept
{
    if (!m_open)
    {
        return;
    }
    m_open = false;
    // A nested fault on this core reads m_pos; the TLV bytes must be in place first.
    std::atomic_signal_fence(std::memory_order_release);
    m_pos += k_tlv_header_size + m_open_len;
}

bool record_writer::add(tlv type, const void* value, std::size_t len) noexcept
{
    std::uint8_t* p = open(type, len);
    if (p == nullptr)
    {
        return false;
    }
    const auto* src = static_cast<const std::uint8_t*>(value);
    for (std::size_t i = 0; i < len; ++i)
    {
        p[i] = src[i];
    }
    commit();
    return true;
}

bool record_writer::add_registers(const std::uint8_t* ids, const std::uint64_t* values,
                                  std::size_t n) noexcept
{
    std::uint8_t* p = open(tlv::registers, n * 9U);
    if (p == nullptr)
    {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        p[i * 9U] = ids[i];
        put64(p + i * 9U + 1U, values[i]);
    }
    commit();
    return true;
}

bool record_writer::add_status(const std::uint8_t* ids, const std::uint32_t* values,
                               std::size_t n) noexcept
{
    std::uint8_t* p = open(tlv::fault_status, n * 5U);
    if (p == nullptr)
    {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        p[i * 5U] = ids[i];
        put32(p + i * 5U + 1U, values[i]);
    }
    commit();
    return true;
}

bool record_writer::add_fault_address(std::uint64_t address, address_source source) noexcept
{
    std::uint8_t v[9];
    put64(v, address);
    v[8] = static_cast<std::uint8_t>(source);
    return add(tlv::fault_address, v, sizeof v);
}

bool record_writer::add_nested(std::uint8_t depth, fault_kind kind, std::uint64_t pc) noexcept
{
    std::uint8_t v[10];
    v[0] = depth;
    v[1] = static_cast<std::uint8_t>(kind);
    put64(v + 2, pc);
    return add(tlv::nested_fault, v, sizeof v);
}

void record_writer::set_flags(std::uint8_t f) noexcept
{
    if (active())
    {
        m_dst[7] = f;
    }
}

std::uint8_t record_writer::flags() const noexcept
{
    return active() ? m_dst[7] : 0;
}

bytes_view record_writer::finish() noexcept
{
    if (!active())
    {
        return {};
    }
    const std::size_t total = m_pos + k_crc_size;
    put16(m_dst + 8, static_cast<std::uint16_t>(total));
    put32(m_dst + m_pos, wire::crc32(m_dst, m_pos));
    return {m_dst, total};
}

status validate(bytes_view in, record_header* out) noexcept
{
    if (in.data == nullptr || in.size < k_min_record)
    {
        return status::corrupt;
    }
    const std::uint8_t* p = in.data;
    if (p[0] != k_magic[0] || p[1] != k_magic[1] || p[2] != k_magic[2] || p[3] != k_magic[3])
    {
        return status::corrupt;
    }
    if (p[4] != k_version)
    {
        return status::unsupported;
    }
    const std::size_t len = get16(p + 8);
    if (len < k_min_record || len > in.size)
    {
        return status::corrupt;
    }
    const std::size_t body_end = len - k_crc_size;
    if (wire::crc32(p, body_end) != get32(p + body_end))
    {
        return status::corrupt;
    }
    for (std::size_t pos = k_header_size; pos < body_end;)
    {
        if (body_end - pos < k_tlv_header_size)
        {
            return status::corrupt;
        }
        const std::size_t tl = get16(p + pos + 1);
        if (tl > body_end - pos - k_tlv_header_size || !tlv_length_ok(p[pos], tl))
        {
            return status::corrupt;
        }
        pos += k_tlv_header_size + tl;
    }
    if (out != nullptr)
    {
        out->version = p[4];
        out->arch = static_cast<arch_id>(p[5]);
        out->kind = static_cast<fault_kind>(p[6]);
        out->flags = p[7];
        out->length = static_cast<std::uint16_t>(len);
        out->core = p[10];
        out->sequence = get32(p + 12);
    }
    return status::ok;
}

status parse(bytes_view in, record_visitor& v) noexcept
{
    record_header h;
    const status s = validate(in, &h);
    if (s != status::ok)
    {
        return s;
    }
    v.on_header(h);
    const std::size_t body_end = h.length - k_crc_size;
    for (std::size_t pos = k_header_size; pos < body_end;)
    {
        const std::size_t tl = get16(in.data + pos + 1);
        deliver(in.data[pos], in.data + pos + k_tlv_header_size, tl, v);
        pos += k_tlv_header_size + tl;
    }
    return status::ok;
}

namespace
{
struct lookup final : record_visitor
{
    std::uint8_t want;
    bool status_tlv;
    bool found = false;
    std::uint64_t value = 0;

    lookup(std::uint8_t id, bool st) noexcept
        : want(id)
        , status_tlv(st)
    {
    }
    void on_register(std::uint8_t id, std::uint64_t v) noexcept override
    {
        if (!status_tlv && id == want && !found)
        {
            found = true;
            value = v;
        }
    }
    void on_fault_status(std::uint8_t id, std::uint32_t v) noexcept override
    {
        if (status_tlv && id == want && !found)
        {
            found = true;
            value = v;
        }
    }
};
} // namespace

bool find_register(bytes_view record, std::uint8_t id, std::uint64_t& value) noexcept
{
    lookup l(id, false);
    if (parse(record, l) != status::ok || !l.found)
    {
        return false;
    }
    value = l.value;
    return true;
}

bool find_status(bytes_view record, std::uint8_t id, std::uint32_t& value) noexcept
{
    lookup l(id, true);
    if (parse(record, l) != status::ok || !l.found)
    {
        return false;
    }
    value = static_cast<std::uint32_t>(l.value);
    return true;
}

} // namespace clio::crash
