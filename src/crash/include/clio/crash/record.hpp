// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Crash record v1: writer and bounded parser. Normative layout: docs/CRASH_FORMAT.md.
//
// A record is a 16-byte header, TLV sections and a CRC-32 trailer, all little-endian. The writer
// never allocates and is safe in fault context. The parser accepts arbitrary bytes: every length
// is checked before use and nothing past the declared record length is read.

#pragma once

#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

inline constexpr std::uint8_t k_version = 1;
inline constexpr std::size_t k_header_size = 16;
inline constexpr std::size_t k_crc_size = 4;
inline constexpr std::size_t k_tlv_header_size = 3;
inline constexpr std::size_t k_min_record = k_header_size + k_crc_size;
inline constexpr std::size_t k_max_record = 0xFFFF;
inline constexpr std::size_t k_max_build_id = 32;
inline constexpr std::size_t k_max_context_name = 32;

enum class arch_id : std::uint8_t
{
    unknown = 0,
    armv6m = 1,
    armv7m = 2,
    armv7em = 3,
    armv7a = 4,
    aarch64 = 5,
    x86_64 = 6,
    host = 7,
};

enum class fault_kind : std::uint8_t
{
    unknown = 0,
    hardfault = 1,
    memmanage = 2,
    busfault = 3,
    usagefault = 4,
    data_abort = 5,
    prefetch_abort = 6,
    undefined_instruction = 7,
    nmi = 8,
    posix_signal = 9,
    assertion = 10,
    watchdog = 11,
    software_request = 12,
    secure_fault = 13,
    aarch64_exception = 14,
};

namespace flag
{
inline constexpr std::uint8_t frame_valid = 1U << 0U;
inline constexpr std::uint8_t fpu_frame = 1U << 1U;
inline constexpr std::uint8_t nested = 1U << 2U;
inline constexpr std::uint8_t stack_overflow_suspected = 1U << 3U;
inline constexpr std::uint8_t sp_in_bounds = 1U << 4U;
inline constexpr std::uint8_t timestamp_valid = 1U << 5U;
inline constexpr std::uint8_t snapshot_truncated = 1U << 6U;
inline constexpr std::uint8_t registers_partial = 1U << 7U;
} // namespace flag

enum class tlv : std::uint8_t
{
    registers = 1,        // repeated (u8 id, u64 value)
    fault_status = 2,     // repeated (u8 id, u32 value)
    build_id = 3,         // <= 32 bytes
    time = 4,             // u64 boot id, u64 ticks, u8 clock domain
    context = 5,          // u32 id, <= 32 bytes UTF-8 name
    stack_bounds = 6,     // u64 base, u64 limit, u64 sp
    stack_snapshot = 7,   // u64 start address, bytes
    fault_address = 8,    // u64 address, u8 source
    nested_fault = 9,     // u8 depth, u8 kind, u64 pc
    flight_recorder = 10, // u32 frozen snapshot id
    note = 11,            // UTF-8 text
};

enum class address_source : std::uint8_t
{
    mmfar = 1,
    bfar = 2,
    dfar = 3,
    ifar = 4,
    far_el1 = 5,
    signal_addr = 6, // POSIX siginfo_t::si_addr (Clio extension, see docs/CRASH_FORMAT.md)
};

// Register ids (TLV 1). Full tables in docs/CRASH_FORMAT.md.
namespace reg_m
{
inline constexpr std::uint8_t r0 = 0, r4 = 4, r12 = 12, sp = 13, lr = 14, pc = 15, xpsr = 16,
                              msp = 17, psp = 18, exc_return = 19, control = 20, primask = 21,
                              basepri = 22, faultmask = 23;
} // namespace reg_m
namespace reg_a
{
inline constexpr std::uint8_t r0 = 0, sp = 13, lr = 14, pc = 15, cpsr = 16, spsr = 17;
} // namespace reg_a
namespace reg_a64
{
inline constexpr std::uint8_t x0 = 0, sp = 31, pc = 32, pstate = 33, esr_el1 = 34, far_el1 = 35;
} // namespace reg_a64
namespace reg_x64
{
// DWARF numbering for 0..16; rflags uses DWARF register 49.
inline constexpr std::uint8_t rax = 0, rdx = 1, rcx = 2, rbx = 3, rsi = 4, rdi = 5, rbp = 6,
                              rsp = 7, r8 = 8, rip = 16, rflags = 49;
} // namespace reg_x64

// Fault status ids (TLV 2).
namespace fsr_m
{
inline constexpr std::uint8_t cfsr = 1, hfsr = 2, mmfar = 3, bfar = 4, afsr = 5, shcsr = 6,
                              abfsr = 7, sfsr = 8, sfar = 9;
} // namespace fsr_m
namespace fsr_a
{
inline constexpr std::uint8_t dfsr = 1, ifsr = 2, dfar = 3, ifar = 4;
} // namespace fsr_a
namespace fsr_posix
{
inline constexpr std::uint8_t signo = 1, code = 2, err_no = 3, trapno = 4, error_code = 5;
} // namespace fsr_posix

// Register id holding the program counter / stack pointer for `a`; 0xFF if none is defined.
[[nodiscard]] std::uint8_t pc_register(arch_id a) noexcept;
[[nodiscard]] std::uint8_t sp_register(arch_id a) noexcept;
[[nodiscard]] bool is_64bit(arch_id a) noexcept;

struct record_header
{
    std::uint8_t version = k_version;
    arch_id arch = arch_id::unknown;
    fault_kind kind = fault_kind::unknown;
    std::uint8_t flags = 0;
    std::uint16_t length = 0;
    std::uint8_t core = 0;
    std::uint32_t sequence = 0;
};

// Builds one record in caller memory. TLVs are all-or-nothing: a TLV that does not fit leaves the
// buffer unchanged. size() only advances after a TLV is complete, so an interrupted writer always
// holds a prefix that finish() can seal. `reserve` bytes are held back for append_reserved();
// the CRC trailer space is always held back.
class record_writer
{
public:
    record_writer() noexcept = default;
    record_writer(mutable_bytes dst, std::size_t reserve = 0) noexcept;

    bool begin(const record_header& h) noexcept;

    // Two-phase TLV: open() writes the TLV header and returns space for `len` value bytes, or
    // nullptr when it does not fit; commit() publishes it. Nothing is visible before commit().
    [[nodiscard]] std::uint8_t* open(tlv type, std::size_t len) noexcept;
    void commit() noexcept;

    bool add(tlv type, const void* value, std::size_t len) noexcept;
    bool add_registers(const std::uint8_t* ids, const std::uint64_t* values,
                       std::size_t n) noexcept;
    bool add_status(const std::uint8_t* ids, const std::uint32_t* values, std::size_t n) noexcept;
    bool add_fault_address(std::uint64_t address, address_source source) noexcept;
    bool add_nested(std::uint8_t depth, fault_kind kind, std::uint64_t pc) noexcept;

    // Largest TLV value that open() would accept now.
    [[nodiscard]] std::size_t available() const noexcept;
    // Releases the reserved bytes for the following TLVs (nested-fault path).
    void use_reserve() noexcept
    {
        m_limit = m_cap;
    }

    void set_flags(std::uint8_t f) noexcept;
    [[nodiscard]] std::uint8_t flags() const noexcept;
    [[nodiscard]] bool active() const noexcept
    {
        return m_dst != nullptr && m_pos >= k_header_size;
    }
    [[nodiscard]] std::size_t size() const noexcept
    {
        return m_pos;
    }

    // Writes the length and CRC for the TLVs committed so far. The writer stays usable: more TLVs
    // may be added and finish() called again. Returns an empty view if begin() did not succeed.
    bytes_view finish() noexcept;

private:
    std::uint8_t* m_dst = nullptr;
    std::size_t m_cap = 0;   // bytes usable for header + TLVs (CRC excluded)
    std::size_t m_limit = 0; // m_cap minus the reserve
    std::size_t m_pos = 0;
    std::size_t m_open_len = 0;
    bool m_open = false;
};

// Receives a validated record. Every callback has an empty default. The destructor is protected
// and non-virtual: visitors are never deleted through this base, so no operator delete (and no
// heap) is pulled into freestanding links.
class record_visitor
{
public:
    virtual void on_header(const record_header&) noexcept {}
    virtual void on_register(std::uint8_t, std::uint64_t) noexcept {}
    virtual void on_fault_status(std::uint8_t, std::uint32_t) noexcept {}
    virtual void on_build_id(bytes_view) noexcept {}
    virtual void on_time(std::uint64_t, std::uint64_t, std::uint8_t) noexcept {}
    virtual void on_context(std::uint32_t, bytes_view) noexcept {}
    virtual void on_stack_bounds(std::uint64_t, std::uint64_t, std::uint64_t) noexcept {}
    virtual void on_stack_snapshot(std::uint64_t, bytes_view) noexcept {}
    virtual void on_fault_address(std::uint64_t, address_source) noexcept {}
    virtual void on_nested(std::uint8_t, fault_kind, std::uint64_t) noexcept {}
    virtual void on_flight_recorder(std::uint32_t) noexcept {}
    virtual void on_note(bytes_view) noexcept {}
    virtual void on_unknown(std::uint8_t, bytes_view) noexcept {}

protected:
    ~record_visitor() = default;
};

// Checks magic, version, length, CRC and the structure of every TLV. Bytes after the declared
// length are ignored. Returns ok, corrupt (malformed or CRC mismatch) or unsupported (version).
[[nodiscard]] status validate(bytes_view in, record_header* out = nullptr) noexcept;

// validate(), then delivers the header and each TLV in record order. The visitor is called only
// for records that validated completely.
[[nodiscard]] status parse(bytes_view in, record_visitor& v) noexcept;

// Convenience lookups over a validated record (each is one parse pass).
[[nodiscard]] bool find_register(bytes_view record, std::uint8_t id, std::uint64_t& value) noexcept;
[[nodiscard]] bool find_status(bytes_view record, std::uint8_t id, std::uint32_t& value) noexcept;

} // namespace clio::crash
