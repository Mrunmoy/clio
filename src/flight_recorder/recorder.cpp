// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/flight_recorder/recorder.hpp"

#include "clio/core/wire.hpp"
#include "layout.hpp"

#include <atomic>
#include <bit>
#include <cstring>

static_assert(std::endian::native == std::endian::little,
              "control words are updated in place as native 32-bit atomics; the layout is LE");
static_assert(std::atomic_ref<std::uint32_t>::required_alignment <= 4);

// ARMv6-M (Cortex-M0/M0+) has no compare-and-swap: define CLIO_FLIGHT_RECORDER_CS_ONLY=1 to
// compile the lock-free path out. format()/attach() then require a critical_section.
#ifndef CLIO_FLIGHT_RECORDER_CS_ONLY
#define CLIO_FLIGHT_RECORDER_CS_ONLY 0
#endif

namespace clio::flight_recorder
{

using namespace detail;

namespace
{

constexpr std::uint32_t k_max_cas_attempts = 32;

std::atomic_ref<std::uint32_t> word(std::uint8_t* base, std::size_t off) noexcept
{
    return std::atomic_ref<std::uint32_t>(*reinterpret_cast<std::uint32_t*>(base + off));
}

bool valid_region(mutable_bytes region) noexcept
{
    return region.data != nullptr &&
           (reinterpret_cast<std::uintptr_t>(region.data) % k_region_alignment) == 0 &&
           region.size >= region_size(k_record_header_size + 4U);
}

void write_header_copy(std::uint8_t* dst, std::uint32_t cap, std::uint32_t nonce,
                       std::uint64_t boot_id, policy pol, std::uint8_t trig_level,
                       std::uint32_t post, const std::uint8_t* build_id, std::uint8_t build_len,
                       const clock_domain& clk) noexcept
{
    std::memset(dst, 0, k_header_copy_size);
    st32(dst + h_magic, k_magic);
    st16(dst + h_version, k_layout_version);
    st16(dst + h_copy_size, static_cast<std::uint16_t>(k_header_copy_size));
    st32(dst + h_capacity, cap);
    st32(dst + h_nonce, nonce);
    st64(dst + h_boot_id, boot_id);
    dst[h_policy] = static_cast<std::uint8_t>(pol);
    dst[h_trigger_level] = trig_level;
    dst[h_build_id_len] = build_len;
    if (build_len != 0)
    {
        std::memcpy(dst + h_build_id, build_id, build_len);
    }
    dst[h_clock_id] = clk.id;
    dst[h_clock_kind] = static_cast<std::uint8_t>(clk.kind);
    dst[h_clock_sync] = static_cast<std::uint8_t>(clk.sync);
    dst[h_clock_bits] = clk.counter_bits;
    st64(dst + h_clock_freq, clk.frequency_hz);
    st32(dst + h_clock_uncertainty, clk.uncertainty_ns);
    st32(dst + h_post_trigger, post);
    st32(dst + h_crc, wire::crc32(dst, h_crc));
}

std::uint32_t mix_nonce(std::uint32_t seed, std::uint64_t boot_id, std::uint32_t previous) noexcept
{
    std::uint8_t b[16];
    st32(b, seed);
    st64(b + 4, boot_id);
    st32(b + 12, previous);
    return wire::crc32(b, sizeof(b), 0x46524543U);
}

} // namespace

std::uint32_t recorder::load(std::size_t off) const noexcept
{
    return word(m_base, off).load(std::memory_order_acquire);
}

void recorder::store(std::size_t off, std::uint32_t v) noexcept
{
    word(m_base, off).store(v, std::memory_order_release);
}

std::uint32_t recorder::fetch_add(std::size_t off, std::uint32_t v) noexcept
{
    if (m_cs != nullptr)
    {
        const std::uint32_t s = m_cs->enter(m_cs->ctx);
        const std::uint32_t old = word(m_base, off).load(std::memory_order_acquire);
        word(m_base, off).store(old + v, std::memory_order_release);
        m_cs->exit(m_cs->ctx, s);
        return old;
    }
#if CLIO_FLIGHT_RECORDER_CS_ONLY
    return 0;
#else
    return word(m_base, off).fetch_add(v, std::memory_order_acq_rel);
#endif
}

std::uint32_t recorder::fetch_or(std::size_t off, std::uint32_t v) noexcept
{
    if (m_cs != nullptr)
    {
        const std::uint32_t s = m_cs->enter(m_cs->ctx);
        const std::uint32_t old = word(m_base, off).load(std::memory_order_acquire);
        word(m_base, off).store(old | v, std::memory_order_release);
        m_cs->exit(m_cs->ctx, s);
        return old;
    }
#if CLIO_FLIGHT_RECORDER_CS_ONLY
    return 0;
#else
    return word(m_base, off).fetch_or(v, std::memory_order_acq_rel);
#endif
}

bool recorder::cas(std::size_t off, std::uint32_t& expected, std::uint32_t desired) noexcept
{
    if (m_cs != nullptr)
    {
        const std::uint32_t s = m_cs->enter(m_cs->ctx);
        const std::uint32_t cur = word(m_base, off).load(std::memory_order_acquire);
        const bool hit = cur == expected;
        if (hit)
        {
            word(m_base, off).store(desired, std::memory_order_release);
        }
        else
        {
            expected = cur;
        }
        m_cs->exit(m_cs->ctx, s);
        return hit;
    }
#if CLIO_FLIGHT_RECORDER_CS_ONLY
    (void)desired;
    return false;
#else
    return word(m_base, off)
        .compare_exchange_strong(expected, desired, std::memory_order_acq_rel,
                                 std::memory_order_acquire);
#endif
}

void recorder::saturating_add(std::size_t off, bool bounded) noexcept
{
    std::uint32_t cur = load(off);
    for (std::uint32_t attempt = 0;
         cur != 0xFFFFFFFFU && (!bounded || attempt < k_max_cas_attempts); ++attempt)
    {
        if (cas(off, cur, cur + 1U))
        {
            return;
        }
    }
}

status recorder::format(mutable_bytes region, const config& cfg) noexcept
{
    if (!valid_region(region) || cfg.build_id.size > k_max_build_id ||
        (cfg.build_id.size != 0 && cfg.build_id.data == nullptr) ||
        (cfg.cs != nullptr && (cfg.cs->enter == nullptr || cfg.cs->exit == nullptr)) ||
        (CLIO_FLIGHT_RECORDER_CS_ONLY != 0 && cfg.cs == nullptr))
    {
        return status::invalid_argument;
    }
    std::size_t cap = (region.size - k_data_offset) & ~std::size_t{3};
    if (cap > k_max_capacity)
    {
        cap = k_max_capacity;
    }

    std::uint32_t previous = 0;
    region_info old{};
    if (parse_region(bytes_view{region.data, region.size}, old) == status::ok)
    {
        previous = old.nonce + 1U;
    }
    const std::uint32_t nonce = mix_nonce(cfg.nonce, cfg.boot_id, previous);

    m_base = nullptr;
    std::memset(region.data, 0, k_data_offset + cap);
    std::uint8_t hdr[k_header_copy_size];
    write_header_copy(hdr, static_cast<std::uint32_t>(cap), nonce, cfg.boot_id, cfg.overflow,
                      static_cast<std::uint8_t>(cfg.trigger_level), cfg.post_trigger_records,
                      cfg.build_id.data, static_cast<std::uint8_t>(cfg.build_id.size), cfg.clock);
    std::memcpy(region.data + k_backup_header_offset, hdr, k_header_copy_size);
    std::memcpy(region.data + k_primary_header_offset, hdr, k_header_copy_size);

    m_base = region.data;
    m_region_size = region.size;
    m_cap = static_cast<std::uint32_t>(cap);
    m_nonce = nonce;
    m_policy = cfg.overflow;
    m_trigger_level = static_cast<std::uint8_t>(cfg.trigger_level);
    m_cs = cfg.cs;
    store(c_post_remaining, cfg.post_trigger_records);
    return status::ok;
}

status recorder::attach(mutable_bytes region, attach_result* out,
                        const critical_section* cs) noexcept
{
    if (!valid_region(region) || (cs != nullptr && (cs->enter == nullptr || cs->exit == nullptr)) ||
        (CLIO_FLIGHT_RECORDER_CS_ONLY != 0 && cs == nullptr))
    {
        return status::invalid_argument;
    }
    region_info info{};
    const status st = parse_region(bytes_view{region.data, region.size}, info);
    if (st != status::ok)
    {
        return st;
    }
    bool repaired = info.header_repaired;
    if (info.header_repaired)
    {
        std::memcpy(region.data + k_primary_header_offset, region.data + k_backup_header_offset,
                    k_header_copy_size);
    }
    else if (std::memcmp(region.data + k_primary_header_offset,
                         region.data + k_backup_header_offset, k_header_copy_size) != 0)
    {
        std::memcpy(region.data + k_backup_header_offset, region.data + k_primary_header_offset,
                    k_header_copy_size);
        repaired = true;
    }

    m_base = region.data;
    m_region_size = region.size;
    m_cap = info.capacity;
    m_nonce = info.nonce;
    m_policy = info.overflow;
    m_trigger_level = info.trigger_level;
    m_cs = cs;

    attach_result res{};
    res.header_repaired = repaired;
    const std::uint32_t head = load(c_head);
    res.was_frozen = (head & k_head_frozen) != 0;
    res.in_flight_at_reset = (head & k_head_inflight_mask) >> k_head_inflight_shift;
    // Open reservations belonged to contexts that no longer exist.
    store(c_head, head & ~k_head_inflight_mask);
    if (!res.was_frozen)
    {
        (void)freeze(trigger_reason::recovered, 0);
    }
    res.reason = static_cast<trigger_reason>(load(c_trigger_word) & 0xFFU);
    if (out != nullptr)
    {
        *out = res;
    }
    return status::ok;
}

status recorder::clear(std::uint64_t boot_id) noexcept
{
    if (m_base == nullptr)
    {
        return status::detached;
    }
    region_info info{};
    if (parse_region(bytes_view{m_base, m_region_size}, info) != status::ok)
    {
        return status::corrupt;
    }
    config cfg{};
    cfg.overflow = info.overflow;
    cfg.boot_id = boot_id;
    cfg.build_id = bytes_view{info.build_id, info.build_id_len};
    cfg.clock = info.clock;
    cfg.trigger_level = static_cast<level>(info.trigger_level);
    cfg.post_trigger_records = info.post_trigger_records;
    cfg.nonce = info.nonce;
    cfg.cs = m_cs;
    // build_id points into `info`, which outlives format().
    return format(mutable_bytes{m_base, m_region_size}, cfg);
}

status recorder::reserve_position(std::uint32_t total, std::uint32_t& rec_off) noexcept
{
    const auto compute = [&](std::uint32_t h, std::uint32_t& next) noexcept -> status
    {
        if ((h & k_head_frozen) != 0)
        {
            return status::disabled;
        }
        const std::uint32_t inflight = (h & k_head_inflight_mask) >> k_head_inflight_shift;
        if (inflight >= k_max_in_flight)
        {
            return status::busy;
        }
        const std::uint32_t off = (h & k_head_offset_mask) * 4U;
        std::uint32_t end = 0;
        if (off <= m_cap && total <= m_cap - off)
        {
            rec_off = off;
            end = off + total;
        }
        else if (m_policy == policy::drop_newest)
        {
            return status::no_space;
        }
        else
        {
            // Wrap to offset 0 only when no reservation from the current lap is still in flight.
            // Observing inflight == 0 in the c_head CAS establishes a release-acquire
            // happens-before edge from every prior producer's completion (fetch_add on c_head) to
            // this and all subsequent laps, so no bytes in the data area are ever overwritten
            // concurrently.
            if (inflight != 0)
            {
                return status::busy;
            }
            rec_off = 0;
            end = total;
        }
        next = ((inflight + 1U) << k_head_inflight_shift) | (end / 4U);
        return status::ok;
    };

    std::uint32_t h = load(c_head);
    for (std::uint32_t attempt = 0; attempt < k_max_cas_attempts; ++attempt)
    {
        std::uint32_t next = 0;
        const status st = compute(h, next);
        if (st != status::ok)
        {
            return st;
        }
        if (cas(c_head, h, next))
        {
            return status::ok;
        }
    }
    return status::busy;
}

status recorder::reserve(std::size_t length, reservation& r) noexcept
{
    r = reservation{};
    if (m_base == nullptr)
    {
        return status::detached;
    }
    if (length == 0)
    {
        return status::invalid_argument;
    }
    if (length > m_cap - k_record_header_size)
    {
        saturating_add(c_dropped);
        return status::no_space;
    }
    const std::uint32_t total = record_footprint(length);
    std::uint32_t rec_off = 0;
    const status st = reserve_position(total, rec_off);
    if (st != status::ok)
    {
        saturating_add(c_dropped);
        return st;
    }
    const std::uint32_t seq = fetch_add(c_next_seq, 1U);
    std::uint8_t* p = m_base + k_data_offset + rec_off;
    // Invalidate whatever header was here before touching the rest of the record.
    word(p, r_word0).store(make_word0(k_state_reserved, seq), std::memory_order_release);
    // Same-core observers (fault handler, debugger halt) must see the invalidated header before
    // any payload byte. Cross-core decoders only trust records whose CRC matches.
    std::atomic_signal_fence(std::memory_order_seq_cst);
    std::uint8_t meta[8];
    st32(meta, seq);
    st32(meta + 4, static_cast<std::uint32_t>(length));
    std::memcpy(p + r_sequence, meta, sizeof(meta));

    r.data = p + k_record_header_size;
    r.length = static_cast<std::uint32_t>(length);
    r.offset = rec_off;
    r.sequence = seq;
    r.crc = wire::crc32(meta, sizeof(meta), m_nonce);
    return status::ok;
}

status recorder::write(reservation& r, const void* src, std::size_t n) noexcept
{
    if (!r || src == nullptr || n > r.length - r.written)
    {
        return status::invalid_argument;
    }
    std::memcpy(r.data + r.written, src, n);
    r.crc = wire::crc32(src, n, r.crc);
    r.written += static_cast<std::uint32_t>(n);
    return status::ok;
}

void recorder::abort(reservation& r) noexcept
{
    if (!r)
    {
        return;
    }
    const std::size_t off = k_data_offset + r.offset;
    std::uint32_t expected = make_word0(k_state_reserved, r.sequence);
    (void)cas(off, expected, make_word0(k_state_aborted, r.sequence));
    saturating_add(c_failed);
    (void)fetch_add(c_head, 0U - (1U << k_head_inflight_shift));
    r = reservation{};
}

status recorder::commit(reservation& r) noexcept
{
    if (!r)
    {
        return status::invalid_argument;
    }
    if (r.written != r.length)
    {
        abort(r);
        return status::invalid_argument;
    }
    std::uint8_t* p = r.data - k_record_header_size;
    // Wrapping is blocked while any reservation is in flight, so this record's bytes are owned
    // exclusively until in_flight is decremented below.
    st32(p + r_crc, r.crc);

    const std::uint32_t seq = r.sequence;
    const std::uint32_t rec_off = r.offset;
    const std::uint8_t lvl = r.lvl;
    r = reservation{};
    if ((load(c_head) & k_head_frozen) != 0)
    {
        saturating_add(c_failed);
        (void)fetch_add(c_head, 0U - (1U << k_head_inflight_shift));
        return status::disabled;
    }
    std::uint32_t expected = make_word0(k_state_reserved, seq);
    if (!cas(k_data_offset + rec_off, expected, make_word0(k_state_committed, seq)))
    {
        saturating_add(c_failed);
        (void)fetch_add(c_head, 0U - (1U << k_head_inflight_shift));
        return status::no_space;
    }
    saturating_add(c_committed);
    // Decrement in_flight AFTER word0 CAS and c_committed update so snapshot() observing
    // frozen && in_flight == 0 is guaranteed to see all committed records and counters.
    (void)fetch_add(c_head, 0U - (1U << k_head_inflight_shift));

    const bool severe = m_trigger_level != static_cast<std::uint8_t>(level::off) && lvl != 0xFFU &&
                        lvl >= m_trigger_level;
    if (!severe || !trigger_internal(trigger_reason::severity, lvl, seq, seq))
    {
        count_after_trigger();
    }
    return status::ok;
}

status recorder::append(bytes_view record, level lvl) noexcept
{
    if (record.data == nullptr && record.size != 0)
    {
        return status::invalid_argument;
    }
    reservation r{};
    status st = reserve(record.size, r);
    if (st != status::ok)
    {
        return st;
    }
    r.lvl = static_cast<std::uint8_t>(lvl);
    (void)write(r, record.data, record.size);
    return commit(r);
}

status recorder::append(bytes_view record) noexcept
{
    level lvl = static_cast<level>(0xFFU);
    if (record.data != nullptr && record.size >= wire::k_header_size && record.data[0] >= 1U &&
        record.data[0] <= 9U && record.data[2] <= static_cast<std::uint8_t>(level::emergency))
    {
        lvl = static_cast<level>(record.data[2]);
    }
    return append(record, lvl);
}

bool recorder::trigger_internal(trigger_reason reason, std::uint8_t lvl, std::uint32_t code,
                                std::uint32_t seq) noexcept
{
    saturating_add(c_triggers);
    std::uint32_t expected = 0;
    const std::uint32_t tw = static_cast<std::uint32_t>(reason) | (std::uint32_t{lvl} << 8U);
    if (!cas(c_trigger_word, expected, tw))
    {
        return false; // repeated trigger: the first one defines the window
    }
    store(c_trigger_seq, seq);
    store(c_trigger_code, code);
    if (load(c_post_remaining) == 0)
    {
        (void)freeze(reason, code);
    }
    return true;
}

void recorder::count_after_trigger() noexcept
{
    if ((load(c_trigger_word) & 0xFFU) == 0)
    {
        return;
    }
    std::uint32_t rem = load(c_post_remaining);
    for (std::uint32_t attempt = 0; attempt < k_max_cas_attempts && rem != 0; ++attempt)
    {
        if (cas(c_post_remaining, rem, rem - 1U))
        {
            if (rem == 1U)
            {
                (void)freeze(static_cast<trigger_reason>(load(c_trigger_word) & 0xFFU),
                             load(c_trigger_code));
            }
            return;
        }
    }
}

status recorder::trigger(std::uint32_t code) noexcept
{
    if (m_base == nullptr)
    {
        return status::detached;
    }
    if (frozen())
    {
        saturating_add(c_triggers);
        return status::disabled;
    }
    trigger_internal(trigger_reason::application, 0, code, load(c_next_seq));
    return status::ok;
}

bool recorder::freeze(trigger_reason reason, std::uint32_t code) noexcept
{
    if (m_base == nullptr)
    {
        return false;
    }
    const std::uint32_t old = fetch_or(c_head, k_head_frozen);
    if ((old & k_head_frozen) != 0)
    {
        return false;
    }
    store(c_freeze_seq, load(c_next_seq));
    std::uint32_t expected = 0;
    if (cas(c_trigger_word, expected, static_cast<std::uint32_t>(reason)))
    {
        store(c_trigger_seq, load(c_next_seq));
        store(c_trigger_code, code);
    }
    (void)fetch_or(c_trigger_word, static_cast<std::uint32_t>(reason) << 16U);
    return true;
}

void recorder::freeze_from_fault(std::uint32_t fault_code) noexcept
{
    if (m_base != nullptr && !freeze(trigger_reason::fault, fault_code))
    {
        saturating_add(c_triggers, true);
    }
}

bool recorder::frozen() const noexcept
{
    return m_base != nullptr && (load(c_head) & k_head_frozen) != 0;
}

bytes_view recorder::region() const noexcept
{
    return bytes_view{m_base, m_base == nullptr ? 0 : k_data_offset + m_cap};
}

stats recorder::get_stats() const noexcept
{
    stats s{};
    if (m_base != nullptr)
    {
        std::uint8_t ctl[k_data_offset - k_control_offset] = {};
        for (std::size_t off = k_control_offset; off < k_data_offset; off += 4)
        {
            st32(ctl + (off - k_control_offset), load(off));
        }
        s = read_control(ctl);
    }
    return s;
}

status recorder::snapshot(mutable_bytes dst, std::size_t& written) const noexcept
{
    written = 0;
    if (m_base == nullptr)
    {
        return status::detached;
    }
    const std::uint32_t head = load(c_head);
    if ((head & k_head_frozen) == 0 || (head & k_head_inflight_mask) != 0)
    {
        return status::busy;
    }
    const std::size_t n = k_data_offset + m_cap;
    if (dst.data == nullptr || dst.size < n)
    {
        return status::no_space;
    }
    // Headers are immutable after format/attach; control words may still receive atomic updates
    // from late post-freeze calls (e.g. c_dropped, c_triggers), so read them atomically; the data
    // area is immutable once frozen && in_flight == 0 (synchronized via c_head acquire above).
    std::memcpy(dst.data, m_base, k_control_offset);
    for (std::size_t off = k_control_offset; off < k_data_offset; off += 4)
    {
        st32(dst.data + off, load(off));
    }
    std::memcpy(dst.data + k_data_offset, m_base + k_data_offset, m_cap);
    written = n;
    return status::ok;
}

} // namespace clio::flight_recorder
