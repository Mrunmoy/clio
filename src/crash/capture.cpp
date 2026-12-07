// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/capture.hpp"

#include "atomic_ops.hpp"

#include <atomic>

namespace clio::crash
{

namespace
{
struct core_state
{
    std::uint32_t depth = 0;
    record_writer writer;
    emergency_store* store = nullptr;
    std::size_t slot = 0;
    status store_status = status::not_found;
};

std::atomic<const capture_config*> s_cfg{nullptr};
core_state s_cores[emergency_store::k_max_cores];

void put64(std::uint8_t* p, std::uint64_t v) noexcept
{
    for (unsigned i = 0; i < 8; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}

void publish(core_state& st, bytes_view rec) noexcept
{
    if (st.store_status == status::ok)
    {
        st.store->publish(st.slot, rec.size);
    }
}

bool notify(const capture_config& cfg, const core_state& st, const fault_report& r, bytes_view rec,
            bool nested) noexcept
{
    if (cfg.output.valid())
    {
        write_text(rec, cfg.output);
        if (cfg.print_hex)
        {
            write_hex(rec, cfg.output);
        }
    }
    if (cfg.on_crash == nullptr)
    {
        return false;
    }
    crash_event ev;
    ev.report = &r;
    ev.record = rec;
    ev.slot = st.slot;
    ev.store_status = st.store_status;
    ev.nested = nested;
    return cfg.on_crash(cfg.on_crash_ctx, ev);
}

std::uint8_t add_stack_bounds(const capture_config& cfg, record_writer& w,
                              const fault_report& r) noexcept
{
    if (!r.sp_valid)
    {
        return 0;
    }
    std::uint64_t base = 0;
    std::uint64_t limit = 0;
    bool known = cfg.stack_bounds != nullptr &&
                 cfg.stack_bounds(cfg.os_ctx, r.core, r.sp, base, limit) && base < limit;
    if (!known)
    {
        const memory_region* reg = cfg.regions.find(r.sp, 1);
        if (reg == nullptr && r.sp > 0)
        {
            // An empty full-descending stack starts at reg->base + reg->size (one past the last
            // byte of RAM).
            const memory_region* prev = cfg.regions.find(r.sp - 1U, 1);
            if (prev != nullptr && prev->base + prev->size == r.sp)
            {
                reg = prev;
            }
        }
        if (reg == nullptr)
        {
            return 0;
        }
        base = reg->base;
        limit = reg->base + reg->size;
    }
    std::uint8_t v[24];
    put64(v, base);
    put64(v + 8, limit);
    put64(v + 16, r.sp);
    w.add(tlv::stack_bounds, v, sizeof v);
    // A full descending stack has sp == limit; sp == base means every byte is used.
    if (r.sp >= base && r.sp <= limit)
    {
        return flag::sp_in_bounds;
    }
    return r.sp < base ? flag::stack_overflow_suspected : 0;
}

std::uint8_t add_snapshot(const capture_config& cfg, record_writer& w,
                          const fault_report& r) noexcept
{
    if (r.snapshot_start == 0 || cfg.max_snapshot == 0)
    {
        return 0;
    }
    const memory_region* reg = cfg.regions.find(r.snapshot_start, 1);
    if (reg == nullptr)
    {
        return 0;
    }
    const std::uint64_t to_end = reg->base + reg->size - r.snapshot_start;
    std::size_t want =
        cfg.max_snapshot < to_end ? cfg.max_snapshot : static_cast<std::size_t>(to_end);
    const std::size_t room = w.available();
    if (room <= 8)
    {
        return flag::snapshot_truncated;
    }
    std::uint8_t truncated = 0;
    if (want > room - 8)
    {
        want = (room - 8) & ~std::size_t{3};
        truncated = flag::snapshot_truncated;
    }
    const std::size_t pos_before = w.size();
    std::uint8_t* p = w.open(tlv::stack_snapshot, 8 + want);
    if (p == nullptr)
    {
        return flag::snapshot_truncated;
    }
    put64(p, r.snapshot_start);
    std::size_t copied = 0;
    while (copied < want)
    {
        std::uint8_t chunk[32];
        const std::size_t take = (want - copied) < sizeof chunk ? (want - copied) : sizeof chunk;
        const bool ok = cfg.regions.read(r.snapshot_start + copied, chunk, take);
        std::atomic_signal_fence(std::memory_order_acquire);
        if ((w.flags() & flag::nested) != 0 && w.size() != pos_before)
        {
            // A nested fault committed a nested_fault TLV at pos_before while this TLV was open.
            // Abort without overwriting the committed TLV or committing this open TLV.
            return flag::snapshot_truncated;
        }
        if (!ok)
        {
            return truncated;
        }
        for (std::size_t i = 0; i < take; ++i)
        {
            p[8 + copied + i] = chunk[i];
        }
        copied += take;
    }
    w.commit();
    return truncated;
}

bool primary(const capture_config& cfg, core_state& st, fault_report& r) noexcept
{
    std::uint8_t fallback[k_fallback_record];
    bool frozen = false;
    std::uint32_t fr_id = 0;
    if (cfg.freeze_flight_recorder != nullptr)
    {
        fr_id = cfg.freeze_flight_recorder(cfg.flight_recorder_ctx);
        frozen = true;
    }

    mutable_bytes buf{fallback, sizeof fallback};
    st.store = cfg.store;
    st.store_status = status::not_found;
    std::uint32_t seq = 0;
    if (cfg.store != nullptr && cfg.store->attached())
    {
        std::size_t slot = 0;
        st.store_status = cfg.store->claim(r.core, slot);
        if (st.store_status == status::ok)
        {
            st.slot = slot;
            buf = cfg.store->buffer(slot);
        }
        seq = cfg.store->next_sequence();
    }

    record_writer& w = st.writer;
    w = record_writer(buf, k_nested_reserve);
    record_header h;
    h.arch = r.arch;
    h.kind = r.kind;
    h.flags = r.flags;
    h.core = r.core;
    h.sequence = seq;
    w.begin(h);

    std::uint8_t flags = r.flags;
    if (!w.add_registers(r.reg_ids, r.reg_values, r.reg_count))
    {
        flags |= flag::registers_partial;
    }
    if (r.status_count != 0)
    {
        w.add_status(r.status_ids, r.status_values, r.status_count);
    }
    for (std::size_t i = 0; i < r.address_count; ++i)
    {
        w.add_fault_address(r.addresses[i], r.address_sources[i]);
    }
    if (cfg.clock.valid())
    {
        std::uint8_t v[17];
        put64(v, cfg.boot_id);
        put64(v + 8, cfg.clock.now());
        v[16] = cfg.clock.domain.id;
        if (w.add(tlv::time, v, sizeof v))
        {
            flags |= flag::timestamp_valid;
        }
    }
    if (cfg.context.context_id != nullptr)
    {
        std::uint8_t v[4 + k_max_context_name];
        const std::uint32_t id = cfg.context.context_id(cfg.context.ctx);
        for (unsigned i = 0; i < 4; ++i)
        {
            v[i] = static_cast<std::uint8_t>(id >> (8U * i));
        }
        std::size_t n = 0;
        if (cfg.context_name != nullptr)
        {
            n = cfg.context_name(cfg.os_ctx, id, reinterpret_cast<char*>(v + 4),
                                 k_max_context_name);
            n = n > k_max_context_name ? k_max_context_name : n;
        }
        w.add(tlv::context, v, 4 + n);
    }
    if (cfg.build_id.data != nullptr && cfg.build_id.size != 0)
    {
        w.add(tlv::build_id, cfg.build_id.data,
              cfg.build_id.size > k_max_build_id ? k_max_build_id : cfg.build_id.size);
    }
    flags |= add_stack_bounds(cfg, w, r);
    if (frozen)
    {
        std::uint8_t v[4];
        for (unsigned i = 0; i < 4; ++i)
        {
            v[i] = static_cast<std::uint8_t>(fr_id >> (8U * i));
        }
        w.add(tlv::flight_recorder, v, sizeof v);
    }
    if (r.note != nullptr)
    {
        std::size_t n = 0;
        const std::size_t cap = w.available();
        while (n < cap && r.note[n] != '\0')
        {
            ++n;
        }
        w.add(tlv::note, r.note, n);
    }
    flags |= add_snapshot(cfg, w, r);
    w.set_flags(static_cast<std::uint8_t>(flags | (w.flags() & flag::nested)));
    const bytes_view rec = w.finish();
    publish(st, rec);
    return notify(cfg, st, r, rec, false);
}

bool nested(const capture_config& cfg, core_state& st, const fault_report& r) noexcept
{
    record_writer& w = st.writer;
    if (!w.active())
    {
        crash_event ev;
        ev.report = &r;
        ev.nested = true;
        return cfg.on_crash != nullptr && cfg.on_crash(cfg.on_crash_ctx, ev);
    }
    w.use_reserve();
    w.add_nested(1, r.kind, r.pc);
    w.set_flags(static_cast<std::uint8_t>(w.flags() | flag::nested));
    const bytes_view rec = w.finish();
    publish(st, rec);
    return notify(cfg, st, r, rec, true);
}
} // namespace

void install(const capture_config* cfg) noexcept
{
    s_cfg.store(nullptr, std::memory_order_release);
    for (core_state& st : s_cores)
    {
        st = core_state{};
    }
    s_cfg.store(cfg, std::memory_order_release);
}

const capture_config* installed() noexcept
{
    return s_cfg.load(std::memory_order_acquire);
}

bool handle_fault(fault_report& report) noexcept
{
    const capture_config* cfg = s_cfg.load(std::memory_order_acquire);
    if (CLIO_ENABLE_CRASH_CAPTURE == 0 || cfg == nullptr ||
        report.core >= emergency_store::k_max_cores)
    {
        return false;
    }
    core_state& st = s_cores[report.core];
    const std::uint32_t depth = detail::fetch_add32(&st.depth, 1U);
    bool resume = false;
    if (depth == 0)
    {
        resume = primary(*cfg, st, report);
        st.writer = record_writer{};
    }
    else if (depth == 1)
    {
        resume = nested(*cfg, st, report);
    }
    detail::fetch_add32(&st.depth, ~std::uint32_t{0});
    return resume;
}

bool capture_active(std::uint8_t core) noexcept
{
    return core < emergency_store::k_max_cores && detail::load32(&s_cores[core].depth) != 0;
}

} // namespace clio::crash
