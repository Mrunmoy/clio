// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Small sinks: null (accept and discard), callback (forward to a function pointer) and memory
// (bounded buffer of framed records the application reads back).

#pragma once

#include "clio/sinks/frame_queue.hpp"
#include "clio/sinks/sink.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::sinks
{

// Accepts every record and keeps nothing. Useful to measure dispatch cost and as a placeholder.
class null_sink final : public sink
{
public:
    status consume(const wire::parsed_record&, bytes_view) noexcept override
    {
        return status::ok;
    }
};

// Forwards each record to `fn`. The callback runs in the consumer context, must not block and
// must copy anything it keeps (views are valid only during the call). Its return value is
// classified like consume().
class callback_sink final : public sink
{
public:
    using function = status (*)(void* ctx, const wire::parsed_record& rec, bytes_view raw) noexcept;

    callback_sink() noexcept = default;
    callback_sink(function fn, void* ctx) noexcept
        : m_fn(fn)
        , m_ctx(ctx)
    {
    }

    status consume(const wire::parsed_record& rec, bytes_view raw) noexcept override
    {
        return m_fn != nullptr ? m_fn(m_ctx, rec, raw) : status::unsupported;
    }

private:
    function m_fn = nullptr;
    void* m_ctx = nullptr;
};

// Stores each record as one frame (docs/EVENT_FORMAT.md "Framing": COBS(record || crc32) 0x00)
// in caller-owned memory. When full, new records are dropped (drop-newest) and counted. The
// byte stream returned by read() is a valid capture body (prepend "CLIOCAP1" for a file).
//
// Context: consume() in the consumer context; read()/bytes_available() from one reader context
// (may differ from the consumer; single-producer / single-consumer).
class memory_sink final : public sink
{
public:
    // Smallest useful capacity holds one maximum-size frame.
    static constexpr std::size_t k_max_frame =
        wire::cobs_max_encoded(CLIO_MAX_EVENT_SIZE + 4U) + 1U;

    [[nodiscard]] status init(void* memory, std::size_t capacity) noexcept
    {
        return m_queue.init(memory, capacity);
    }

    status consume(const wire::parsed_record& rec, bytes_view raw) noexcept override;

    // Copies up to cap framed bytes and releases them. Returns the byte count.
    std::size_t read(std::uint8_t* dst, std::size_t cap) noexcept
    {
        return m_queue.read(dst, cap);
    }
    // Reader context only.
    [[nodiscard]] std::size_t bytes_available() const noexcept
    {
        return m_queue.unread_bytes();
    }
    [[nodiscard]] std::size_t frames_available() const noexcept
    {
        return m_queue.frames();
    }

private:
    frame_queue m_queue;
};

} // namespace clio::sinks
