// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Persistent diagnostic journal: a log-structured circular journal over erase blocks of an
// injected storage backend (NOR/NAND flash partition, SD/eMMC block range, FRAM). Byte layout and
// recovery rules: docs/JOURNAL.md (normative).
//
// - Records are opaque payloads (normally Clio records). Each record carries a header CRC, a
//   payload CRC and a separate commit marker programmed last, so a torn write is detected.
// - mount() never erases or initialises storage it does not recognise: it returns
//   status::not_formatted. format() and clear() are the only calls that destroy contents.
// - Old blocks are erased only when the journal wraps into them.
// - accepted: append() validated the request. written: header, payload and commit marker were
//   programmed (append() returned ok). durable: a later sync() returned ok.
// - CRC-32 detects accidental corruption. It is not authentication: anyone with write access to
//   the medium can forge records.
//
// Context: one writer. All calls are task context and may block for as long as the backend
// does, except append_emergency(), which is bounded when the backend declares emergency_safe.
// The journal allocates nothing; the caller supplies a scratch buffer.

#pragma once

#include "clio/core/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clio::journal
{

struct geometry
{
    std::uint32_t total_size = 0;   // bytes available to the journal
    std::uint32_t read_size = 1;    // read granularity (address and length alignment)
    std::uint32_t program_size = 1; // program granularity (address and length alignment)
    std::uint32_t erase_size = 0;   // erase block size; the journal's block unit
    std::uint8_t erased_value = 0xFF;
    bool erase_required = true;  // false: block device (SD/eMMC/FRAM), blocks are overwritten
    bool emergency_safe = false; // backend has a polled, bounded write path usable in a fault
};

// Storage backend. Addresses are relative to the start of the journal partition. The journal
// only issues read/program at multiples of read_size/program_size and erase at block starts.
class storage
{
public:
    [[nodiscard]] virtual geometry geom() const noexcept = 0;
    virtual status read(std::uint32_t addr, void* dst, std::size_t n) noexcept = 0;
    virtual status program(std::uint32_t addr, const void* src, std::size_t n) noexcept = 0;
    virtual status erase(std::uint32_t block_addr) noexcept = 0; // one erase block
    // Barrier: every program issued before returns ok is on the medium. Default: no cache.
    virtual status sync() noexcept
    {
        return status::ok;
    }

protected:
    ~storage() = default;
};

inline constexpr std::uint32_t k_block_magic = 0x424A4C43U;  // "CLJB"
inline constexpr std::uint32_t k_record_magic = 0x524A4C43U; // "CLJR"
inline constexpr std::uint32_t k_commit_magic = 0x434A4C43U; // "CLJC"
inline constexpr std::uint16_t k_layout_version = 1;
inline constexpr std::size_t k_block_header_size = 32;
inline constexpr std::size_t k_record_header_size = 24;
inline constexpr std::size_t k_commit_size = 8;
inline constexpr std::size_t k_min_scratch = 64;

struct config
{
    std::uint32_t journal_id = 1;  // non-zero; blocks with another id are foreign
    std::uint32_t max_blocks = 0;  // 0 = every erase block of the partition (at least 2)
    std::uint32_t max_records = 0; // 0 = unlimited; enumeration returns the newest N
    // mount(): a partition whose every byte reads as erased_value counts as an empty journal.
    // Off by default: blank media is then reported as not_formatted like any unknown content.
    bool erased_is_empty = false;
    // At least max(read_size, program_size, k_min_scratch) bytes. Larger is faster.
    mutable_bytes scratch{};
};

struct record_info
{
    std::uint32_t sequence = 0;
    std::uint32_t length = 0;
    std::uint32_t block_sequence = 0;
};

struct stats
{
    std::uint32_t accepted = 0;     // append requests that passed validation
    std::uint32_t written = 0;      // appends fully programmed including the commit marker
    std::uint32_t write_failed = 0; // accepted but not written (backend error, power loss)
    std::uint32_t rejected = 0;     // invalid argument / not mounted
    std::uint32_t next_sequence = 0;
    std::uint32_t last_written_sequence = 0;
    std::uint32_t durable_sequence = 0; // valid if has_durable
    bool has_written = false;
    bool has_durable = false;
    std::uint32_t blocks = 0;        // blocks managed
    std::uint32_t erases = 0;        // erase operations issued since mount/format
    std::uint32_t sealed_blocks = 0; // blocks abandoned after a torn write at mount
};

struct enumerate_summary
{
    std::size_t records = 0;    // complete records visited
    std::size_t incomplete = 0; // valid header but payload or commit marker missing/corrupt
    std::size_t skipped = 0;    // complete records older than max_records
    std::size_t blocks = 0;     // blocks of this journal visited
    std::size_t gaps = 0;       // sequence discontinuities between consecutive records
};

// Called oldest to newest. Return false to stop.
using record_visitor = bool (*)(void* ctx, const record_info& info, bytes_view payload) noexcept;
using byte_sink = status (*)(void* ctx, bytes_view bytes) noexcept;

class journal
{
public:
    explicit journal(storage& backend) noexcept
        : m_storage(backend)
    {
    }
    journal(const journal&) = delete;
    journal& operator=(const journal&) = delete;

    // Destroys the partition contents and starts an empty journal.
    status format(const config& cfg) noexcept;
    // Recovers an existing journal. never modifies storage. not_formatted: nothing of this
    // journal found (and, unless erased_is_empty, blank media too).
    status mount(const config& cfg) noexcept;
    // Erases every block and starts again with continuing sequence numbers.
    status clear() noexcept;

    status append(bytes_view payload) noexcept;
    status sync() noexcept;
    // Fault-context append: unsupported unless the backend is emergency_safe; never erases;
    // busy if another operation was interrupted; no_space if the current block is full.
    status append_emergency(bytes_view payload) noexcept;

    // `payload_buf` must hold max_payload() bytes.
    status for_each(mutable_bytes payload_buf, record_visitor visit, void* ctx,
                    enumerate_summary* summary = nullptr) noexcept;
    // Writes "CLIOCAP1" then one frame (docs/EVENT_FORMAT.md, Framing) per record, oldest first.
    // `frame_buf` must hold wire::cobs_max_encoded(max_payload() + 4) + 1 bytes.
    status export_capture(mutable_bytes payload_buf, mutable_bytes frame_buf, byte_sink sink,
                          void* ctx) noexcept;

    [[nodiscard]] bool mounted() const noexcept
    {
        return m_mounted.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t max_payload() const noexcept;
    [[nodiscard]] stats get_stats() const noexcept
    {
        return m_stats;
    }

private:
    struct block_header
    {
        std::uint32_t block_seq = 0;
        std::uint32_t first_seq = 0;
    };
    enum class end_kind : std::uint8_t
    {
        clean,  // erased bytes where the next header would be
        full,   // no room for another record
        invalid // unrecognisable bytes (torn header, stale data, corruption)
    };
    struct walk_result
    {
        std::uint32_t end = 0;
        std::uint32_t next_seq = 0;
        end_kind kind = end_kind::clean;
        bool stopped = false;
    };
    struct walk_hooks
    {
        mutable_bytes payload_buf{};
        bool (*on_record)(void* ctx, const record_info&, bytes_view) noexcept = nullptr;
        void (*on_incomplete)(void* ctx) noexcept = nullptr;
        void* ctx = nullptr;
    };

    status setup(const config& cfg) noexcept;
    status read_bytes(std::uint32_t addr, void* dst, std::size_t n) noexcept;
    status crc_range(std::uint32_t addr, std::size_t n, std::uint32_t& crc) noexcept;
    status is_erased(std::uint32_t addr, std::size_t n, bool& erased) noexcept;
    status program_stream(std::uint32_t addr, const std::uint8_t* head, std::size_t head_len,
                          const std::uint8_t* body, std::size_t body_len) noexcept;
    bool read_block_header(std::uint32_t idx, block_header& out) noexcept;
    walk_result walk_block(std::uint32_t idx, const block_header& h,
                           const walk_hooks& hooks) noexcept;
    status open_block(std::uint32_t idx, bool already_erased = false) noexcept;
    status write_record(bytes_view payload) noexcept;
    status append_impl(bytes_view payload, bool emergency) noexcept;
    status sync_locked() noexcept;
    status wipe_all() noexcept;
    [[nodiscard]] std::uint32_t footprint(std::uint32_t len) const noexcept;
    [[nodiscard]] std::uint32_t block_addr(std::uint32_t idx) const noexcept
    {
        return idx * m_geom.erase_size;
    }

    storage& m_storage;
    geometry m_geom{};
    config m_cfg{};
    std::uint32_t m_scratch_len = 0; // usable scratch bytes (multiple of read and program size)
    std::uint32_t m_nblocks = 0;
    std::uint32_t m_hsize = 0; // block header footprint
    std::uint32_t m_msize = 0; // commit marker footprint
    std::uint32_t m_cur = 0;
    std::uint32_t m_cur_bseq = 0;
    std::uint32_t m_pos = 0;
    std::uint32_t m_next_seq = 0;
    std::uint32_t m_next_bseq = 1;
    bool m_cur_open = false;
    std::atomic<bool> m_mounted{false};
    std::atomic<bool> m_busy{false};
    stats m_stats{};
};

} // namespace clio::journal
