// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Sink that writes framed records to an injected byte transport (UART, USB CDC, TCP socket,
// TLS session, UDP socket...) through a bounded staging buffer.
//
// Transport contract:
// - write(ctx, data, len) is non-blocking and returns the number of bytes accepted (0..len).
//   Fewer than len means "no more room now". A datagram transport (config.datagram) accepts a
//   whole frame (returns len) or nothing (returns 0).
// - ready(ctx), optional, reports without side effects whether write would accept a byte.
// - The transport reports availability changes by calling notify_writable(),
//   notify_connected() and notify_disconnected(). These only set atomic flags and are safe from
//   any context, including ISRs (e.g. a UART TX-empty interrupt) and from inside write().
//
// Behaviour:
// - consume() encodes a record into a frame and stages it whole, or reports it dropped when the
//   staging buffer is full. It never waits for the transport.
// - poll()/consume() move staged bytes while the link is writable. After a short write the sink
//   stops calling write() and ready() until notify_writable() (no polling of an unavailable
//   transport). With config.transport_notifies = false the transport cannot notify; ready() is
//   then queried once per poll() instead.
// - While disconnected nothing is written; records keep being staged until the buffer is full.
//   On reconnection the unsent remainder of a partly written frame is discarded and counted as
//   dropped (the peer never saw its beginning), and for byte streams a 0x00 delimiter is sent
//   first so the receiver resynchronises (docs/EVENT_FORMAT.md "Framing").

#pragma once

#include "clio/sinks/frame_queue.hpp"
#include "clio/sinks/sink.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clio::sinks
{

// Sentinel returned by transport::write() to signal a non-retryable write error (e.g. a closed
// or errored datagram socket) so stream_sink counts the failure without reporting bytes written
// or wedging the queue.
inline constexpr std::size_t k_transport_error = ~std::size_t{0};

struct transport
{
    std::size_t (*write)(void* ctx, const std::uint8_t* data, std::size_t len) noexcept = nullptr;
    bool (*ready)(void* ctx) noexcept = nullptr;
    void* ctx = nullptr;
};

enum class link_state : std::uint8_t
{
    disconnected = 0,
    waiting = 1, // connected, transport full; waiting for notify_writable()
    writable = 2,
};

struct stream_sink_config
{
    bool datagram = false;          // one frame per write(), never split
    bool transport_notifies = true; // transport calls notify_writable()
    bool start_connected = true;
    bool resync_delimiter = true; // send 0x00 before the first frame after a reconnection
    std::uint16_t max_writes_per_poll = 32;
};

struct stream_stats
{
    std::uint32_t bytes_written = 0;
    std::uint32_t write_calls = 0;
    std::uint32_t short_writes = 0;
    std::uint32_t reconnects = 0;
    std::uint32_t discarded_partial = 0; // frames cut by a reconnection
};

class stream_sink : public sink
{
public:
    // Largest frame produced by the default encoder.
    static constexpr std::size_t k_max_frame =
        wire::cobs_max_encoded(CLIO_MAX_EVENT_SIZE + 4U) + 1U;

    stream_sink() noexcept = default;
    ~stream_sink() = default;

    // staging: caller-owned memory for framed bytes; must hold at least one frame plus 2 bytes.
    [[nodiscard]] status init(const transport& t, void* staging, std::size_t staging_size,
                              const stream_sink_config& cfg = {}) noexcept;

    status consume(const wire::parsed_record& rec, bytes_view raw) noexcept override;
    status poll() noexcept override;
    status flush() noexcept override;

    void notify_writable() noexcept;
    void notify_connected() noexcept;
    void notify_disconnected() noexcept;

    [[nodiscard]] link_state state() const noexcept
    {
        return static_cast<link_state>(m_state.load(std::memory_order_relaxed));
    }
    [[nodiscard]] std::size_t staged_bytes() const noexcept
    {
        return m_queue.used_bytes();
    }
    [[nodiscard]] std::size_t staged_frames() const noexcept
    {
        return m_queue.frames();
    }
    [[nodiscard]] stream_stats stream_statistics() const noexcept;

protected:
    // Encodes `rec` and stages it with stage(). Default: Clio frame (COBS + CRC-32 + 0x00).
    // Derived sinks (e.g. syslog) override this to produce another wire format.
    virtual status encode(const wire::parsed_record& rec, bytes_view raw) noexcept;

    // Stages one frame whole. Returns no_space if it does not fit.
    status stage(const std::uint8_t* frame, std::size_t n) noexcept;

private:
    void apply_events() noexcept;
    void pump() noexcept;

    transport m_transport{};
    stream_sink_config m_cfg{};
    frame_queue m_queue;

    std::atomic<std::uint8_t> m_state{static_cast<std::uint8_t>(link_state::disconnected)};
    std::atomic<std::uint32_t> m_connect_gen{0};
    std::atomic<bool> m_want_connected{false};
    std::atomic<bool> m_writable_event{false};
    std::uint32_t m_seen_gen = 0;
    bool m_need_delimiter = false;

    std::atomic<std::uint32_t> m_bytes_written{0};
    std::atomic<std::uint32_t> m_write_calls{0};
    std::atomic<std::uint32_t> m_short_writes{0};
    std::atomic<std::uint32_t> m_reconnects{0};
    std::atomic<std::uint32_t> m_discarded_partial{0};
};

} // namespace clio::sinks
