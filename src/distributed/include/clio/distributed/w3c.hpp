// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// W3C Trace Context (Recommendation, version 00): `traceparent` and `tracestate` parsing and
// formatting, and propagation through an injected key/value carrier. Section numbers refer to
// https://www.w3.org/TR/trace-context/.
//
// The carrier abstracts the transport: HTTP headers, MQTT/CoAP options, a UART or USB frame with
// key/value fields, an IPC message. Clio does not implement any transport. Header names are
// case-insensitive in HTTP (3.2.1, 3.3.1): a carrier for such a protocol must match keys
// case-insensitively; Clio always sets lowercase names.
//
// Context: all functions are reentrant (no global state) and bounded by their inputs and by the
// fixed capacities below. No allocation. Stack use: extract() about 2 * CLIO_TRACESTATE_MAX_BYTES
// + 0.3 KiB, inject() and tracestate::set() about 1.1 * CLIO_TRACESTATE_MAX_BYTES + 0.5 KiB; a
// tracestate object is about CLIO_TRACESTATE_MAX_BYTES + 200 bytes.

#pragma once

#include "clio/core/types.hpp"
#include "clio/distributed/trace_context.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

#ifndef CLIO_TRACESTATE_MAX_BYTES
#define CLIO_TRACESTATE_MAX_BYTES 512
#endif

namespace clio::distributed
{

inline constexpr std::size_t k_traceparent_len = 55;
inline constexpr std::string_view k_traceparent_key = "traceparent";
inline constexpr std::string_view k_tracestate_key = "tracestate";

struct traceparent
{
    std::uint8_t version = 0;
    trace_id trace;
    span_id parent;
    std::uint8_t flags = 0; // only flags known to version 00 (sampled); others ignored (4.3)
};

// Parses a traceparent value. invalid_argument when the header must be ignored (the caller
// starts a new trace and drops tracestate, 4.3):
// - version: 2 lowercase hex characters followed by '-'; ff is invalid (3.2.2.1, 3.2.4).
// - version 00: exactly 55 characters, `00-<32 hex>-<16 hex>-<2 hex>`, lowercase hex only
//   (3.2.2), trace-id and parent-id not all zero (3.2.2.3, 3.2.2.4).
// - higher versions: at least 55 characters; the 00 fields are parsed and the character after
//   the flags must be '-' or the end (3.2.4).
status parse_traceparent(std::string_view text, traceparent& out) noexcept;

// Formats version 00 from a span context (parent-id = ctx.span, unknown flags cleared). Writes
// 55 characters and a NUL; returns 55, or 0 if cap < 56 or the context is invalid.
std::size_t format_traceparent(const span_context& ctx, char* out, std::size_t cap) noexcept;

// Remote parent context from a parsed traceparent: span = the caller's parent-id, remote = true.
[[nodiscard]] span_context to_remote_context(const traceparent& tp) noexcept;

// tracestate list (3.3) with fixed storage: at most 32 members and CLIO_TRACESTATE_MAX_BYTES
// bytes of keys and values. Order is preserved; position 0 is the leftmost member.
class tracestate
{
public:
    static constexpr std::size_t k_max_members = 32;
    static constexpr std::size_t k_max_bytes = CLIO_TRACESTATE_MAX_BYTES;
    // Members longer than this are dropped first when truncating (3.3.1.5).
    static constexpr std::size_t k_long_member = 128;

    // Parses one combined header value (3.3.1.1). invalid_argument if the value is malformed
    // (bad key or value, duplicate key, more than 32 members): the state is then empty, i.e. the
    // whole header is discarded (allowed by 4.3). Members that do not fit k_max_bytes are
    // dropped per 3.3.1.5 and the result is truncated (status::truncated).
    status parse(std::string_view text) noexcept;
    // Several header fields are combined in order with ',' (3.3.1.1, RFC 7230 3.2.2).
    status parse(const std::string_view* fields, std::size_t count) noexcept;

    void clear() noexcept
    {
        m_count = 0;
        m_used = 0;
    }
    [[nodiscard]] std::size_t size() const noexcept
    {
        return m_count;
    }
    [[nodiscard]] std::string_view key(std::size_t i) const noexcept;
    [[nodiscard]] std::string_view value(std::size_t i) const noexcept;
    [[nodiscard]] bool get(std::string_view key, std::string_view& value) const noexcept;

    // Adds or updates a member and moves it to the front (3.5). Validates key and value
    // (invalid_argument). When the list is full or storage runs out, members are dropped per
    // 3.3.1.5 (longest-first above 128 characters, then from the end) and status::truncated is
    // returned; no_space if the new member alone does not fit.
    status set(std::string_view key, std::string_view value) noexcept;
    status erase(std::string_view key) noexcept;

    // Writes `k=v,k=v` (no optional whitespace) and a NUL. If the result would exceed
    // min(limit, cap - 1) characters, whole members are left out per 3.3.1.5. Returns the length
    // written (0 for an empty list or cap == 0).
    std::size_t format(char* out, std::size_t cap, std::size_t limit = 512) const noexcept;

    [[nodiscard]] static bool valid_key(std::string_view k) noexcept;
    [[nodiscard]] static bool valid_value(std::string_view v) noexcept;

private:
    struct member
    {
        std::uint16_t offset;
        std::uint16_t key_len;
        std::uint16_t value_len;
    };
    status store(const std::string_view* keys, const std::string_view* values, std::size_t n,
                 bool& truncated, bool protect_first = false) noexcept;
    [[nodiscard]] std::size_t find(std::string_view key) const noexcept;

    char m_buf[k_max_bytes]{};
    member m_members[k_max_members]{};
    std::uint8_t m_count = 0;
    std::uint16_t m_used = 0;
};

// Key/value carrier for propagation.
struct carrier
{
    status (*set)(void* ctx, std::string_view key, std::string_view value) noexcept = nullptr;
    // Copies the value of `key` into dst (up to cap bytes) and stores its length. not_found if
    // absent; no_space if longer than cap.
    status (*get)(void* ctx, std::string_view key, char* dst, std::size_t cap,
                  std::size_t& len) noexcept = nullptr;
    void* ctx = nullptr;
};

// Writes traceparent (and tracestate if given and non-empty). invalid_argument for an invalid
// context; the carrier's status otherwise.
status inject(const carrier& c, const span_context& ctx, const tracestate* ts = nullptr) noexcept;

// Reads traceparent (and tracestate). Returns:
// - ok: `out` is the remote parent context; `ts` (if given) holds the parsed tracestate, or is
//   empty if tracestate was absent, invalid, or longer than 2 * CLIO_TRACESTATE_MAX_BYTES on
//   the wire (a bad tracestate never affects traceparent, 3.3).
// - not_found: no traceparent; `ts` is cleared (a tracestate without traceparent is discarded,
//   4.2).
// - invalid_argument: traceparent invalid; `ts` is cleared and the caller restarts the trace
//   (4.3).
status extract(const carrier& c, span_context& out, tracestate* ts = nullptr) noexcept;

} // namespace clio::distributed
