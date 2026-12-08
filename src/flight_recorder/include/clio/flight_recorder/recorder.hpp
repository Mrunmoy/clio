// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Bounded circular flight recorder over caller-owned or linker-provisioned memory.
//
// Records are opaque byte strings (normally Clio records, docs/EVENT_FORMAT.md). The region is
// self-describing so it can be decoded on the host from a raw dump and recovered after a reset
// that preserves RAM. Byte layout: docs/FLIGHT_RECORDER.md (normative).
//
// Concurrency contract
// - reserve()/write()/commit()/abort()/append(): task and ISR context, any number of concurrent
//   producers on any core. Lock-free (compare-and-swap on one position word, bounded retries),
//   never blocks, never allocates. With an injected critical_section (ARMv6-M) the position update
//   runs inside it in constant time; copying and CRC computation never do.
// - Race-free overwrite ownership: within a lap, reservations occupy strictly disjoint ranges.
//   In overwrite_oldest mode, wrapping back to offset 0 requires in_flight == 0 (if another
//   reservation is still open at the end of a lap, the wrapping reservation returns status::busy
//   and is counted in dropped). Observing in_flight == 0 in the c_head CAS establishes a formal
//   release-acquire happens-before edge from all prior producers to the new lap, so no bytes are
//   ever overwritten concurrently.
// - freeze() / freeze_from_fault() / trigger(): any context including fault handlers. One atomic
//   read-modify-write plus a few stores; no loop that waits for another context.
// - format() / attach() / clear() / snapshot(): not concurrent with producers (boot or after
//   freeze). They are linear in the region size.
//
// A record is in the frozen image only if its commit passed the freeze check. Reservations still
// open when the region is frozen can never commit; the decoder excludes them.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::flight_recorder
{

inline constexpr std::uint32_t k_magic = 0x52464C43U; // "CLFR" little-endian
inline constexpr std::uint16_t k_layout_version = 1;
inline constexpr std::size_t k_header_copy_size = 96;
inline constexpr std::size_t k_primary_header_offset = 0;
inline constexpr std::size_t k_backup_header_offset = 96;
inline constexpr std::size_t k_control_offset = 192;
inline constexpr std::size_t k_data_offset = 240;
inline constexpr std::size_t k_record_header_size = 16;
inline constexpr std::size_t k_max_build_id = 32;
inline constexpr std::size_t k_region_alignment = 8;
inline constexpr std::uint32_t k_max_capacity = ((1U << 24U) - 1U) * 4U;
inline constexpr std::uint32_t k_max_in_flight = 127;

// Record states (low byte of the record's first word).
inline constexpr std::uint8_t k_state_reserved = 0x52;  // 'R'
inline constexpr std::uint8_t k_state_committed = 0x43; // 'C'
inline constexpr std::uint8_t k_state_aborted = 0x41;   // 'A'

[[nodiscard]] constexpr std::size_t region_size(std::size_t capacity) noexcept
{
    return k_data_offset + capacity;
}

[[nodiscard]] constexpr std::uint32_t record_footprint(std::size_t payload) noexcept
{
    return static_cast<std::uint32_t>((k_record_header_size + payload + 3U) & ~std::size_t{3});
}

enum class policy : std::uint8_t
{
    overwrite_oldest = 0, // a new record overwrites the oldest bytes
    drop_newest = 1,      // once the data area is full, new records are rejected
};

enum class trigger_reason : std::uint8_t
{
    none = 0,
    severity = 1,    // a record at or above the trigger level was committed
    application = 2, // trigger() called
    fault = 3,       // freeze_from_fault()
    recovered = 4,   // attach() found a recording region after a reset and froze it
    manual = 5,      // freeze() without a trigger
};

struct config
{
    policy overflow = policy::overwrite_oldest;
    std::uint64_t boot_id = 0;
    bytes_view build_id{}; // at most k_max_build_id bytes
    clock_domain clock{};
    level trigger_level = level::off;       // records at or above this level trigger
    std::uint32_t post_trigger_records = 0; // records kept after a trigger before freezing
    std::uint32_t nonce = 0; // mixed into the record CRC seed; vary it per format if possible
    const critical_section* cs = nullptr; // optional: position updates under this section
};

struct stats
{
    bool frozen = false;
    trigger_reason reason = trigger_reason::none;       // first trigger
    trigger_reason freeze_cause = trigger_reason::none; // what actually froze the region
    std::uint8_t trigger_level = 0;
    std::uint32_t trigger_code = 0;
    std::uint32_t trigger_sequence = 0;
    std::uint32_t triggers = 0;       // all trigger requests, including ignored repeats
    std::uint32_t committed = 0;      // records committed since format (saturating)
    std::uint32_t dropped = 0;        // rejected: frozen, no space, too large, contention
    std::uint32_t failed_commits = 0; // reserved but not committed (frozen, aborted)
    std::uint32_t next_sequence = 0;
    std::uint32_t freeze_sequence = 0; // next_sequence observed by the freezer
    std::uint32_t in_flight = 0;       // open reservations
};

struct attach_result
{
    bool was_frozen = false;      // region was already frozen before the reset
    bool header_repaired = false; // primary header copy was invalid; restored from the backup
    std::uint32_t in_flight_at_reset = 0;
    trigger_reason reason = trigger_reason::none;
};

// Producer handle. The CRC is computed from the bytes passed to write(), never re-read from the
// region, and the reserved byte range is owned exclusively until commit() or abort().
struct reservation
{
    std::uint8_t* data = nullptr;
    std::uint32_t length = 0;
    std::uint32_t offset = 0; // record header offset inside the data area
    std::uint32_t sequence = 0;
    std::uint32_t written = 0;
    std::uint32_t crc = 0;
    std::uint8_t lvl = 0xFF; // level used for the severity trigger; 0xFF = none

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return data != nullptr;
    }
};

class recorder
{
public:
    recorder() noexcept = default;
    recorder(const recorder&) = delete;
    recorder& operator=(const recorder&) = delete;

    // Initialises `region` (destroys its contents). Region must be k_region_alignment aligned
    // and at least region_size(16) bytes; the capacity is the rest rounded down to 4 bytes.
    status format(mutable_bytes region, const config& cfg) noexcept;

    // Validates an existing region without reinterpreting unknown contents.
    //   not_formatted: no header magic; region untouched.
    //   corrupt: header present but both copies fail validation; region untouched.
    //   ok: region adopted. A region that was still recording (reset without freeze) is frozen
    //       with reason `recovered` so its history is kept for export. Call clear() to record.
    status attach(mutable_bytes region, attach_result* out = nullptr,
                  const critical_section* cs = nullptr) noexcept;

    // Discards all records and starts recording with the stored configuration and a new boot id.
    status clear(std::uint64_t boot_id) noexcept;

    status reserve(std::size_t length, reservation& r) noexcept;
    status write(reservation& r, const void* src, std::size_t n) noexcept;
    // Fails with `disabled` if the region froze first, `invalid_argument` if not fully written.
    status commit(reservation& r) noexcept;
    void abort(reservation& r) noexcept;

    // reserve + write + commit. The single-argument form takes the severity from byte 2 of a
    // Clio record (kind 1..9, at least 16 bytes); otherwise no severity trigger applies.
    status append(bytes_view record) noexcept;
    status append(bytes_view record, level lvl) noexcept;

    // Application trigger. The first trigger wins; later ones are counted and ignored.
    status trigger(std::uint32_t code) noexcept;
    // Stops new reservations. Returns true if this call froze the region.
    bool freeze(trigger_reason reason = trigger_reason::manual, std::uint32_t code = 0) noexcept;
    // Fault-handler entry: lock-free, bounded, freezes immediately even inside a post-trigger
    // window.
    void freeze_from_fault(std::uint32_t fault_code) noexcept;

    [[nodiscard]] bool attached() const noexcept
    {
        return m_base != nullptr;
    }
    [[nodiscard]] bool frozen() const noexcept;
    [[nodiscard]] stats get_stats() const noexcept;
    [[nodiscard]] bytes_view region() const noexcept;
    [[nodiscard]] std::uint32_t capacity() const noexcept
    {
        return m_cap;
    }

    // Copies the whole frozen region (headers, control block, data) for export.
    status snapshot(mutable_bytes dst, std::size_t& written) const noexcept;

private:
    status reserve_position(std::uint32_t total, std::uint32_t& rec_off) noexcept;
    bool trigger_internal(trigger_reason reason, std::uint8_t lvl, std::uint32_t code,
                          std::uint32_t seq) noexcept;
    void count_after_trigger() noexcept;
    std::uint32_t fetch_add(std::size_t off, std::uint32_t v) noexcept;
    std::uint32_t fetch_or(std::size_t off, std::uint32_t v) noexcept;
    bool cas(std::size_t off, std::uint32_t& expected, std::uint32_t desired) noexcept;
    void saturating_add(std::size_t off, bool bounded = false) noexcept;
    [[nodiscard]] std::uint32_t load(std::size_t off) const noexcept;
    void store(std::size_t off, std::uint32_t v) noexcept;

    std::uint8_t* m_base = nullptr;
    std::size_t m_region_size = 0;
    std::uint32_t m_cap = 0;
    std::uint32_t m_nonce = 0;
    policy m_policy = policy::overwrite_oldest;
    std::uint8_t m_trigger_level = static_cast<std::uint8_t>(level::off);
    const critical_section* m_cs = nullptr;
};

// ---- Decoding (device or host). Reads untrusted bytes and never writes them. ----

struct region_info
{
    std::uint16_t version = 0;
    std::uint32_t capacity = 0;
    std::uint32_t nonce = 0;
    std::uint64_t boot_id = 0;
    policy overflow = policy::overwrite_oldest;
    std::uint8_t trigger_level = 0;
    std::uint32_t post_trigger_records = 0;
    std::uint8_t build_id_len = 0;
    std::uint8_t build_id[k_max_build_id] = {};
    clock_domain clock{};
    bool header_repaired = false; // primary copy invalid, backup used
    stats control{};              // control block as stored (hints, not integrity-protected)
};

[[nodiscard]] status parse_region(bytes_view region, region_info& out) noexcept;

struct record_ref
{
    std::uint32_t offset = 0; // record header offset inside the data area
    std::uint32_t sequence = 0;
    std::uint32_t length = 0;
};

struct scan_summary
{
    std::size_t records = 0;     // valid committed records (written to `out`, oldest first)
    std::size_t corrupt = 0;     // committed headers whose CRC failed
    std::size_t uncommitted = 0; // reserved / aborted headers (in flight at freeze or reset)
};

// Scans every 4-byte offset of the data area, so it does not depend on the stored write
// position. Returns no_space if `max` is too small (out then holds an unspecified subset).
[[nodiscard]] status scan_records(bytes_view region, const region_info& info, record_ref* out,
                                  std::size_t max, scan_summary& summary) noexcept;

[[nodiscard]] bytes_view record_payload(bytes_view region, const record_ref& ref) noexcept;

} // namespace clio::flight_recorder
