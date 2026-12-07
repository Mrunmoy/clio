// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Distributed trace identities: 128-bit trace ids, 64-bit span ids, parent/child span contexts,
// and device / boot / session identity.
//
// Ids are generated only through an injected random_source. Clio ships no default generator and
// makes no claim about the quality of the one supplied: use a hardware TRNG, a DRBG seeded from
// one, or getrandom() on a host. W3C Trace Context section 6.1: the generator must not be seeded
// from user-identifiable information.
//
// Everything here is plain data and pure functions: safe in any context in which the random
// source is safe. No transport (HTTP/TCP/TLS) is involved; see w3c.hpp for text propagation.

#pragma once

#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::distributed
{

struct random_source
{
    // Fills n bytes. Returns ok, or an error status that is passed through.
    status (*fill)(void* ctx, std::uint8_t* dst, std::size_t n) noexcept = nullptr;
    void* ctx = nullptr;
};

struct trace_id
{
    std::uint8_t bytes[16]{};
    // All-zero is invalid (W3C Trace Context 3.2.2.3).
    [[nodiscard]] bool valid() const noexcept;
    friend bool operator==(const trace_id&, const trace_id&) noexcept = default;
};

struct span_id
{
    std::uint8_t bytes[8]{};
    // All-zero is invalid (W3C Trace Context 3.2.2.4).
    [[nodiscard]] bool valid() const noexcept;
    // Big-endian interpretation, so the hex form of the value equals the W3C text form.
    [[nodiscard]] std::uint64_t value() const noexcept;
    [[nodiscard]] static span_id from_value(std::uint64_t v) noexcept;
    friend bool operator==(const span_id&, const span_id&) noexcept = default;
};

inline constexpr std::uint8_t k_flag_sampled = 0x01;
// Flags defined by traceparent version 00; others are cleared on output (3.2.2.5.2).
inline constexpr std::uint8_t k_known_flags = k_flag_sampled;

struct span_context
{
    trace_id trace;
    span_id span;   // this span
    span_id parent; // all-zero for a root span
    std::uint8_t flags = 0;
    bool remote = false; // context received from another process / device

    [[nodiscard]] bool valid() const noexcept
    {
        return trace.valid() && span.valid();
    }
    [[nodiscard]] bool sampled() const noexcept
    {
        return (flags & k_flag_sampled) != 0;
    }
};

// Generates a valid (non-zero) id. unsupported without a source; the source's error status if
// it fails; corrupt if it returned all-zero bytes four times in a row.
status generate(const random_source& rng, trace_id& out) noexcept;
status generate(const random_source& rng, span_id& out) noexcept;

// New trace: fresh trace id and span id, no parent.
status start_root(const random_source& rng, bool sampled, span_context& out) noexcept;
// Child of `parent` (local or remote): same trace and flags, new span id, parent = parent.span.
// invalid_argument if `parent` is not valid.
status start_child(const random_source& rng, const span_context& parent,
                   span_context& out) noexcept;

// Device and boot identity carried with distributed records. device_id is caller-defined bytes
// (serial number, MAC, hash of a unique id); boot_id comes from a counter the caller persists
// across resets; session_id is random per boot.
struct session_identity
{
    std::uint8_t device_id[16]{};
    std::uint8_t device_id_len = 0;
    std::uint64_t boot_id = 0;
    span_id session_id;
};

status make_session(const random_source& rng, const std::uint8_t* device_id, std::size_t len,
                    std::uint64_t boot_counter, session_identity& out) noexcept;

} // namespace clio::distributed
