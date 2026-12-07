// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/journal/journal.hpp"

#include "clio/core/wire.hpp"

#include <cstring>

namespace clio::journal
{

namespace
{

void st16(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8U);
}
void st32(std::uint8_t* p, std::uint32_t v) noexcept
{
    for (unsigned i = 0; i < 4; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}
std::uint16_t ld16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8U));
}
std::uint32_t ld32(const std::uint8_t* p) noexcept
{
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8U) | (std::uint32_t{p[2]} << 16U) |
           (std::uint32_t{p[3]} << 24U);
}
constexpr std::uint32_t align_up(std::uint32_t v, std::uint32_t a) noexcept
{
    return static_cast<std::uint32_t>((std::uint64_t{v} + std::uint64_t{a} - 1ULL) /
                                      std::uint64_t{a} * std::uint64_t{a});
}

struct busy_guard
{
    std::atomic<bool>& flag;
    explicit busy_guard(std::atomic<bool>& f) noexcept
        : flag(f)
    {
        flag.store(true, std::memory_order_relaxed);
        std::atomic_signal_fence(std::memory_order_seq_cst);
    }
    ~busy_guard() noexcept
    {
        std::atomic_signal_fence(std::memory_order_seq_cst);
        flag.store(false, std::memory_order_relaxed);
    }
    busy_guard(const busy_guard&) = delete;
    busy_guard& operator=(const busy_guard&) = delete;
};

// Block header field offsets.
constexpr std::size_t b_magic = 0;
constexpr std::size_t b_version = 4;
constexpr std::size_t b_size = 6;
constexpr std::size_t b_journal_id = 8;
constexpr std::size_t b_block_seq = 12;
constexpr std::size_t b_first_seq = 16;
constexpr std::size_t b_erase_size = 20;
constexpr std::size_t b_program_size = 24;
constexpr std::size_t b_crc = 28;

// Record header field offsets.
constexpr std::size_t r_magic = 0;
constexpr std::size_t r_length = 4;
constexpr std::size_t r_sequence = 8;
constexpr std::size_t r_block_seq = 12;
constexpr std::size_t r_payload_crc = 16;
constexpr std::size_t r_header_crc = 20;

} // namespace

std::uint32_t journal::footprint(std::uint32_t len) const noexcept
{
    return align_up(static_cast<std::uint32_t>(k_record_header_size) + len, m_geom.program_size) +
           m_msize;
}

std::uint32_t journal::max_payload() const noexcept
{
    if (m_geom.erase_size == 0)
    {
        return 0;
    }
    return m_geom.erase_size - m_hsize - m_msize - static_cast<std::uint32_t>(k_record_header_size);
}

status journal::setup(const config& cfg) noexcept
{
    m_mounted.store(false, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    const geometry g = m_storage.geom();
    if (cfg.journal_id == 0 || g.read_size == 0 || g.program_size == 0 || g.erase_size == 0 ||
        (g.program_size % g.read_size) != 0 || (g.erase_size % g.program_size) != 0 ||
        (g.total_size % g.erase_size) != 0 || cfg.scratch.data == nullptr)
    {
        return status::invalid_argument;
    }
    std::uint32_t scratch =
        static_cast<std::uint32_t>(cfg.scratch.size > 0x7FFFFFFFU ? 0x7FFFFFFFU : cfg.scratch.size);
    scratch = scratch / g.program_size * g.program_size;
    if (scratch < g.program_size || scratch < k_min_scratch)
    {
        return status::invalid_argument;
    }
    std::uint32_t nblocks = g.total_size / g.erase_size;
    if (cfg.max_blocks != 0 && cfg.max_blocks < nblocks)
    {
        nblocks = cfg.max_blocks;
    }
    const std::uint32_t hsize = align_up(k_block_header_size, g.program_size);
    const std::uint32_t msize = align_up(k_commit_size, g.program_size);
    const std::uint32_t min_record = align_up(k_record_header_size + 1U, g.program_size) + msize;
    if (nblocks < 2 || g.erase_size < hsize + min_record)
    {
        return status::invalid_argument;
    }
    m_geom = g;
    m_cfg = cfg;
    m_scratch_len = scratch;
    m_nblocks = nblocks;
    m_hsize = hsize;
    m_msize = msize;
    m_stats = stats{};
    m_stats.blocks = nblocks;
    return status::ok;
}

status journal::read_bytes(std::uint32_t addr, void* dst, std::size_t n) noexcept
{
    auto* out = static_cast<std::uint8_t*>(dst);
    const std::uint32_t r = m_geom.read_size;
    const std::uint32_t chunk_max = m_scratch_len / r * r;
    while (n != 0)
    {
        const std::uint32_t start = addr / r * r;
        const std::uint32_t skip = addr - start;
        std::uint32_t len = align_up(skip + static_cast<std::uint32_t>(n), r);
        if (len > chunk_max)
        {
            len = chunk_max;
        }
        const status st = m_storage.read(start, m_cfg.scratch.data, len);
        if (st != status::ok)
        {
            return st;
        }
        std::size_t take = len - skip;
        if (take > n)
        {
            take = n;
        }
        std::memcpy(out, m_cfg.scratch.data + skip, take);
        out += take;
        n -= take;
        addr += static_cast<std::uint32_t>(take);
    }
    return status::ok;
}

status journal::crc_range(std::uint32_t addr, std::size_t n, std::uint32_t& crc) noexcept
{
    std::uint8_t tmp[64];
    while (n != 0)
    {
        const std::size_t take = n < sizeof(tmp) ? n : sizeof(tmp);
        const status st = read_bytes(addr, tmp, take);
        if (st != status::ok)
        {
            return st;
        }
        crc = wire::crc32(tmp, take, crc);
        addr += static_cast<std::uint32_t>(take);
        n -= take;
    }
    return status::ok;
}

status journal::is_erased(std::uint32_t addr, std::size_t n, bool& erased) noexcept
{
    erased = true;
    std::uint8_t tmp[64];
    while (n != 0)
    {
        const std::size_t take = n < sizeof(tmp) ? n : sizeof(tmp);
        const status st = read_bytes(addr, tmp, take);
        if (st != status::ok)
        {
            return st;
        }
        for (std::size_t i = 0; i < take; ++i)
        {
            if (tmp[i] != m_geom.erased_value)
            {
                erased = false;
                return status::ok;
            }
        }
        addr += static_cast<std::uint32_t>(take);
        n -= take;
    }
    return status::ok;
}

// Programs head || body padded with 0x00 to the program granularity, in scratch-sized chunks.
status journal::program_stream(std::uint32_t addr, const std::uint8_t* head, std::size_t head_len,
                               const std::uint8_t* body, std::size_t body_len) noexcept
{
    const std::size_t total = head_len + body_len;
    const std::size_t padded = align_up(static_cast<std::uint32_t>(total), m_geom.program_size);
    std::size_t done = 0;
    while (done < padded)
    {
        std::size_t len = padded - done;
        if (len > m_scratch_len)
        {
            len = m_scratch_len;
        }
        for (std::size_t i = 0; i < len; ++i)
        {
            const std::size_t at = done + i;
            std::uint8_t b = 0;
            if (at < head_len)
            {
                b = head[at];
            }
            else if (at < total)
            {
                b = body[at - head_len];
            }
            m_cfg.scratch.data[i] = b;
        }
        const status st =
            m_storage.program(addr + static_cast<std::uint32_t>(done), m_cfg.scratch.data, len);
        if (st != status::ok)
        {
            return st;
        }
        done += len;
    }
    return status::ok;
}

bool journal::read_block_header(std::uint32_t idx, block_header& out) noexcept
{
    std::uint8_t h[k_block_header_size];
    if (read_bytes(block_addr(idx), h, sizeof(h)) != status::ok)
    {
        return false;
    }
    if (ld32(h + b_magic) != k_block_magic || ld32(h + b_crc) != wire::crc32(h, b_crc) ||
        ld16(h + b_version) != k_layout_version || ld16(h + b_size) != k_block_header_size ||
        ld32(h + b_journal_id) != m_cfg.journal_id || ld32(h + b_erase_size) != m_geom.erase_size ||
        ld32(h + b_program_size) != m_geom.program_size)
    {
        return false;
    }
    out.block_seq = ld32(h + b_block_seq);
    out.first_seq = ld32(h + b_first_seq);
    return true;
}

journal::walk_result journal::walk_block(std::uint32_t idx, const block_header& bh,
                                         const walk_hooks& hooks) noexcept
{
    walk_result w{};
    const std::uint32_t base = block_addr(idx);
    const std::uint32_t bsize = m_geom.erase_size;
    const std::uint32_t maxp = max_payload();
    std::uint32_t pos = m_hsize;
    std::uint32_t expected = bh.first_seq;
    // Each iteration advances pos by at least one minimal record, so the loop is bounded by
    // erase_size / minimal footprint.
    for (;;)
    {
        w.end = pos;
        w.next_seq = expected;
        if (pos + footprint(1) > bsize)
        {
            w.kind = end_kind::full;
            return w;
        }
        std::uint8_t h[k_record_header_size];
        if (read_bytes(base + pos, h, sizeof(h)) != status::ok)
        {
            w.kind = end_kind::invalid;
            return w;
        }
        bool blank = true;
        for (std::uint8_t b : h)
        {
            blank = blank && b == m_geom.erased_value;
        }
        if (blank)
        {
            w.kind = end_kind::clean;
            return w;
        }
        const std::uint32_t len = ld32(h + r_length);
        const std::uint32_t hcrc = ld32(h + r_header_crc);
        if (ld32(h + r_magic) != k_record_magic ||
            hcrc != wire::crc32(h, r_header_crc, m_cfg.journal_id) ||
            ld32(h + r_block_seq) != bh.block_seq || ld32(h + r_sequence) != expected || len == 0 ||
            len > maxp || pos + footprint(len) > bsize)
        {
            w.kind = end_kind::invalid;
            return w;
        }
        // Header is trustworthy from here: its length can be used to skip an incomplete body.
        bool complete = false;
        bytes_view payload{};
        std::uint32_t crc = m_cfg.journal_id;
        status st = status::ok;
        if (hooks.payload_buf.data != nullptr && hooks.payload_buf.size >= len)
        {
            st = read_bytes(base + pos + k_record_header_size, hooks.payload_buf.data, len);
            crc = wire::crc32(hooks.payload_buf.data, len, crc);
            payload = bytes_view{hooks.payload_buf.data, len};
        }
        else
        {
            st = crc_range(base + pos + static_cast<std::uint32_t>(k_record_header_size), len, crc);
        }
        if (st == status::ok && crc == ld32(h + r_payload_crc))
        {
            std::uint8_t m[k_commit_size];
            const std::uint32_t maddr =
                base + pos + align_up(k_record_header_size + len, m_geom.program_size);
            complete = read_bytes(maddr, m, sizeof(m)) == status::ok && ld32(m) == k_commit_magic &&
                       ld32(m + 4) == ~hcrc;
        }
        if (complete)
        {
            if (hooks.on_record != nullptr &&
                !hooks.on_record(hooks.ctx, record_info{expected, len, bh.block_seq}, payload))
            {
                w.stopped = true;
                return w;
            }
        }
        else if (hooks.on_incomplete != nullptr)
        {
            hooks.on_incomplete(hooks.ctx);
        }
        pos += footprint(len);
        ++expected;
    }
}

status journal::open_block(std::uint32_t idx, bool already_erased) noexcept
{
    const std::uint32_t base = block_addr(idx);
    status st = status::ok;
    if (!already_erased)
    {
        if (m_geom.erase_required)
        {
            ++m_stats.erases;
            st = m_storage.erase(base);
        }
        else
        {
            // Block device: overwrite the block with the erased value so stale data from the
            // previous use can never be read as free space or records. The header goes first in
            // this wipe.
            std::memset(m_cfg.scratch.data, m_geom.erased_value, m_scratch_len);
            for (std::uint32_t off = 0; off < m_geom.erase_size && st == status::ok;
                 off += m_scratch_len)
            {
                std::uint32_t len = m_geom.erase_size - off;
                if (len > m_scratch_len)
                {
                    len = m_scratch_len;
                }
                st = m_storage.program(base + off, m_cfg.scratch.data, len);
            }
            ++m_stats.erases;
        }
        if (st != status::ok)
        {
            if (m_cur_open)
            {
                m_pos = m_geom.erase_size;
            }
            return st;
        }
    }
    std::uint8_t h[k_block_header_size] = {};
    const std::uint32_t bseq = m_next_bseq;
    st32(h + b_magic, k_block_magic);
    st16(h + b_version, k_layout_version);
    st16(h + b_size, static_cast<std::uint16_t>(k_block_header_size));
    st32(h + b_journal_id, m_cfg.journal_id);
    st32(h + b_block_seq, bseq);
    st32(h + b_first_seq, m_next_seq);
    st32(h + b_erase_size, m_geom.erase_size);
    st32(h + b_program_size, m_geom.program_size);
    st32(h + b_crc, wire::crc32(h, b_crc));
    st = program_stream(base, h, sizeof(h), nullptr, 0);
    if (st != status::ok)
    {
        if (m_cur_open)
        {
            m_pos = m_geom.erase_size;
        }
        return st;
    }
    m_next_bseq = bseq + 1U;
    m_cur = idx;
    m_cur_bseq = bseq;
    m_pos = m_hsize;
    m_cur_open = true;
    return status::ok;
}

status journal::write_record(bytes_view payload) noexcept
{
    const auto len = static_cast<std::uint32_t>(payload.size);
    const std::uint32_t seq = m_next_seq++;
    std::uint8_t h[k_record_header_size];
    st32(h + r_magic, k_record_magic);
    st32(h + r_length, len);
    st32(h + r_sequence, seq);
    st32(h + r_block_seq, m_cur_bseq);
    st32(h + r_payload_crc, wire::crc32(payload.data, len, m_cfg.journal_id));
    const std::uint32_t hcrc = wire::crc32(h, r_header_crc, m_cfg.journal_id);
    st32(h + r_header_crc, hcrc);

    const std::uint32_t addr = block_addr(m_cur) + m_pos;
    const std::uint32_t fp = footprint(len);
    // Whatever happens next, this space is consumed.
    const std::uint32_t after = m_pos + fp;
    m_pos = m_geom.erase_size;
    status st = program_stream(addr, h, sizeof(h), payload.data, len);
    if (st != status::ok)
    {
        return st;
    }
    std::uint8_t m[k_commit_size];
    st32(m, k_commit_magic);
    st32(m + 4, ~hcrc);
    st = program_stream(addr + fp - m_msize, m, sizeof(m), nullptr, 0);
    if (st != status::ok)
    {
        return st;
    }
    m_pos = after;
    m_stats.last_written_sequence = seq;
    m_stats.has_written = true;
    m_stats.next_sequence = m_next_seq;
    return status::ok;
}

status journal::append_impl(bytes_view payload, bool emergency) noexcept
{
    if (emergency && m_busy.load(std::memory_order_relaxed))
    {
        ++m_stats.rejected;
        return status::busy;
    }
    if (!m_mounted.load(std::memory_order_relaxed))
    {
        ++m_stats.rejected;
        return status::detached;
    }
    if (payload.size == 0 || payload.data == nullptr || payload.size > max_payload())
    {
        ++m_stats.rejected;
        return status::invalid_argument;
    }
    if (emergency)
    {
        if (!m_geom.emergency_safe)
        {
            ++m_stats.rejected;
            return status::unsupported;
        }
        std::atomic_signal_fence(std::memory_order_acquire);
    }
    ++m_stats.accepted;
    busy_guard guard(m_busy);
    status st = status::ok;
    const std::uint32_t fp = footprint(static_cast<std::uint32_t>(payload.size));
    if (!m_cur_open || m_pos + fp > m_geom.erase_size)
    {
        if (emergency)
        {
            st = status::no_space;
        }
        else
        {
            st = open_block((m_cur + 1U) % m_nblocks);
        }
    }
    if (st == status::ok)
    {
        st = write_record(payload);
    }
    if (st == status::ok && emergency)
    {
        ++m_stats.written;
        return sync_locked();
    }
    if (st == status::ok)
    {
        ++m_stats.written;
    }
    else
    {
        ++m_stats.write_failed;
    }
    return st;
}

status journal::append(bytes_view payload) noexcept
{
    return append_impl(payload, false);
}

status journal::append_emergency(bytes_view payload) noexcept
{
    return append_impl(payload, true);
}

status journal::sync_locked() noexcept
{
    const status st = m_storage.sync();
    if (st == status::ok && m_stats.has_written)
    {
        m_stats.durable_sequence = m_stats.last_written_sequence;
        m_stats.has_durable = true;
    }
    return st;
}

status journal::sync() noexcept
{
    if (!m_mounted.load(std::memory_order_relaxed))
    {
        return status::detached;
    }
    busy_guard guard(m_busy);
    return sync_locked();
}

status journal::wipe_all() noexcept
{
    m_cur_open = false;
    for (std::uint32_t i = 0; i < m_nblocks; ++i)
    {
        status st = status::ok;
        if (m_geom.erase_required)
        {
            st = m_storage.erase(block_addr(i));
        }
        else
        {
            std::memset(m_cfg.scratch.data, m_geom.erased_value, m_scratch_len);
            for (std::uint32_t off = 0; off < m_geom.erase_size && st == status::ok;
                 off += m_scratch_len)
            {
                const std::uint32_t rem = m_geom.erase_size - off;
                st = m_storage.program(block_addr(i) + off, m_cfg.scratch.data,
                                       rem < m_scratch_len ? rem : m_scratch_len);
            }
        }
        ++m_stats.erases;
        if (st != status::ok)
        {
            return st;
        }
    }
    return status::ok;
}

status journal::format(const config& cfg) noexcept
{
    busy_guard guard(m_busy);
    status st = setup(cfg);
    if (st != status::ok)
    {
        return st;
    }
    m_next_seq = 0;
    m_next_bseq = 1;
    st = wipe_all();
    if (st == status::ok)
    {
        st = open_block(0, true);
    }
    if (st == status::ok)
    {
        st = m_storage.sync();
    }
    m_stats.next_sequence = m_next_seq;
    if (st == status::ok)
    {
        std::atomic_signal_fence(std::memory_order_release);
        m_mounted.store(true, std::memory_order_relaxed);
    }
    return st;
}

status journal::clear() noexcept
{
    if (!m_mounted.load(std::memory_order_relaxed))
    {
        return status::detached;
    }
    busy_guard guard(m_busy);
    m_mounted.store(false, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    status st = wipe_all();
    if (st == status::ok)
    {
        st = open_block(0, true);
    }
    if (st == status::ok)
    {
        st = m_storage.sync();
    }
    if (st == status::ok)
    {
        std::atomic_signal_fence(std::memory_order_release);
        m_mounted.store(true, std::memory_order_relaxed);
    }
    return st;
}

status journal::mount(const config& cfg) noexcept
{
    busy_guard guard(m_busy);
    status st = setup(cfg);
    if (st != status::ok)
    {
        return st;
    }
    bool found = false;
    block_header newest{};
    std::uint32_t newest_idx = 0;
    for (std::uint32_t i = 0; i < m_nblocks; ++i)
    {
        block_header h{};
        if (read_block_header(i, h) &&
            (!found || static_cast<std::int32_t>(h.block_seq - newest.block_seq) > 0))
        {
            found = true;
            newest = h;
            newest_idx = i;
        }
    }
    if (!found)
    {
        if (!cfg.erased_is_empty)
        {
            return status::not_formatted;
        }
        bool erased = false;
        st = is_erased(0, std::size_t{m_nblocks} * m_geom.erase_size, erased);
        if (st != status::ok)
        {
            return st;
        }
        if (!erased)
        {
            return status::not_formatted;
        }
        m_cur = m_nblocks - 1U;
        m_cur_open = false;
        m_next_seq = 0;
        m_next_bseq = 1;
        m_stats.next_sequence = 0;
        std::atomic_signal_fence(std::memory_order_release);
        m_mounted.store(true, std::memory_order_relaxed);
        return status::ok;
    }

    const walk_result w = walk_block(newest_idx, newest, walk_hooks{});
    m_cur = newest_idx;
    m_cur_bseq = newest.block_seq;
    m_next_bseq = newest.block_seq + 1U;
    m_next_seq = w.next_seq;
    m_cur_open = true;
    m_pos = w.end;
    bool usable = w.kind == end_kind::clean;
    if (usable)
    {
        // A torn program can leave bytes anywhere after the last good record; only space that
        // reads fully erased is reused.
        bool erased = false;
        st = is_erased(block_addr(m_cur) + w.end, m_geom.erase_size - w.end, erased);
        if (st != status::ok)
        {
            return st;
        }
        usable = erased;
    }
    if (!usable && w.kind != end_kind::full)
    {
        m_pos = m_geom.erase_size;
        ++m_stats.sealed_blocks;
    }
    m_stats.next_sequence = m_next_seq;
    std::atomic_signal_fence(std::memory_order_release);
    m_mounted.store(true, std::memory_order_relaxed);
    return status::ok;
}

namespace
{

struct enum_ctx
{
    record_visitor visit = nullptr;
    void* user = nullptr;
    enumerate_summary sum{};
    std::size_t skip = 0;
    bool have_last = false;
    std::uint32_t last = 0;
    bool stopped = false;
};

bool count_record(void* ctx, const record_info&, bytes_view) noexcept
{
    ++static_cast<enum_ctx*>(ctx)->sum.records;
    return true;
}

bool visit_record(void* ctx, const record_info& info, bytes_view payload) noexcept
{
    auto* c = static_cast<enum_ctx*>(ctx);
    if (c->skip != 0)
    {
        --c->skip;
        ++c->sum.skipped;
        return true;
    }
    if (c->have_last && info.sequence != c->last + 1U)
    {
        ++c->sum.gaps;
    }
    c->have_last = true;
    c->last = info.sequence;
    ++c->sum.records;
    if (!c->visit(c->user, info, payload))
    {
        c->stopped = true;
        return false;
    }
    return true;
}

void count_incomplete(void* ctx) noexcept
{
    ++static_cast<enum_ctx*>(ctx)->sum.incomplete;
}

} // namespace

status journal::for_each(mutable_bytes payload_buf, record_visitor visit, void* ctx,
                         enumerate_summary* summary) noexcept
{
    if (!m_mounted.load(std::memory_order_relaxed))
    {
        return status::detached;
    }
    if (visit == nullptr || payload_buf.data == nullptr || payload_buf.size < max_payload())
    {
        return status::invalid_argument;
    }
    enum_ctx c{};
    c.visit = visit;
    c.user = ctx;
    if (m_cur_open)
    {
        // Blocks are visited oldest first: block (m_cur - k) must carry sequence (bseq - k).
        // A block with an unexpected header (being erased, torn, foreign) is skipped, not fatal.
        const auto visit_chain = [&](const walk_hooks& hooks, bool count_blocks) noexcept
        {
            for (std::uint32_t k = m_nblocks; k-- > 0;)
            {
                const std::uint32_t idx = (m_cur + m_nblocks - k) % m_nblocks;
                block_header h{};
                if (!read_block_header(idx, h) || h.block_seq != m_cur_bseq - k)
                {
                    continue;
                }
                if (count_blocks)
                {
                    ++c.sum.blocks;
                }
                if (walk_block(idx, h, hooks).stopped)
                {
                    return;
                }
            }
        };
        if (m_cfg.max_records != 0)
        {
            visit_chain(walk_hooks{mutable_bytes{}, count_record, nullptr, &c}, false);
            c.skip = c.sum.records > m_cfg.max_records ? c.sum.records - m_cfg.max_records : 0;
            c.sum = enumerate_summary{};
        }
        visit_chain(walk_hooks{payload_buf, visit_record, count_incomplete, &c}, true);
    }
    if (summary != nullptr)
    {
        *summary = c.sum;
    }
    return status::ok;
}

namespace
{

struct export_ctx
{
    mutable_bytes frame{};
    byte_sink sink = nullptr;
    void* user = nullptr;
    status st = status::ok;
};

bool export_record(void* ctx, const record_info&, bytes_view payload) noexcept
{
    auto* c = static_cast<export_ctx*>(ctx);
    const std::size_t n = wire::frame_record(payload, c->frame.data, c->frame.size);
    if (n == 0)
    {
        c->st = status::no_space;
        return false;
    }
    c->st = c->sink(c->user, bytes_view{c->frame.data, n});
    return c->st == status::ok;
}

} // namespace

status journal::export_capture(mutable_bytes payload_buf, mutable_bytes frame_buf, byte_sink sink,
                               void* ctx) noexcept
{
    if (!m_mounted.load(std::memory_order_relaxed))
    {
        return status::detached;
    }
    if (sink == nullptr || frame_buf.data == nullptr || payload_buf.data == nullptr ||
        payload_buf.size < max_payload())
    {
        return status::invalid_argument;
    }
    static constexpr std::uint8_t k_capture_magic[8] = {'C', 'L', 'I', 'O', 'C', 'A', 'P', '1'};
    status st = sink(ctx, bytes_view{k_capture_magic, sizeof(k_capture_magic)});
    if (st != status::ok)
    {
        return st;
    }
    export_ctx c{frame_buf, sink, ctx, status::ok};
    st = for_each(payload_buf, export_record, &c);
    return st != status::ok ? st : c.st;
}

} // namespace clio::journal
