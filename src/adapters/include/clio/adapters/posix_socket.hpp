// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Hosted (Linux / POSIX) transports for clio::sinks::stream_sink and the syslog sink.
//
// udp_socket: connected UDP socket, one datagram per write (RFC 5426). A datagram the kernel
// cannot queue right now (EAGAIN / ENOBUFS) is reported as not written so the sink retries it
// after notify_writable(); any other error loses the datagram and is counted.
//
// tcp_socket: non-blocking TCP connection. write() never blocks: EAGAIN returns the bytes
// accepted so far and arms writability tracking; a hard error (EPIPE, ECONNRESET...) closes the
// socket and calls notify_disconnected() on the attached sink. service() is the event pump: it
// waits (poll(2)) up to a timeout for writability and calls notify_writable(); reconnect()
// re-establishes the connection and calls notify_connected().
//
// Not for embedded targets. Each object is used from one thread, except that the sink
// notifications it issues are the atomic, any-context ones.

#pragma once

#include "clio/core/types.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "clio/sinks/text_sink.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::adapters
{

struct socket_stats
{
    std::uint32_t errors = 0;
    std::uint32_t would_block = 0;
    std::uint32_t disconnects = 0;
};

class udp_socket
{
public:
    udp_socket() noexcept = default;
    udp_socket(const udp_socket&) = delete;
    udp_socket& operator=(const udp_socket&) = delete;
    ~udp_socket();

    // ipv4: dotted quad. Returns io_error with errno preserved on failure.
    [[nodiscard]] status open(const char* ipv4, std::uint16_t port) noexcept;
    void close() noexcept;
    [[nodiscard]] sinks::transport transport() noexcept;
    [[nodiscard]] socket_stats stats() const noexcept
    {
        return m_stats;
    }

private:
    static std::size_t write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept;
    int m_fd = -1;
    socket_stats m_stats{};
};

class tcp_socket
{
public:
    tcp_socket() noexcept = default;
    tcp_socket(const tcp_socket&) = delete;
    tcp_socket& operator=(const tcp_socket&) = delete;
    ~tcp_socket();

    // The sink receives connection and writability notifications.
    void attach(sinks::stream_sink* s) noexcept
    {
        m_sink = s;
    }
    // Connects (waiting at most timeout_ms) and notifies the sink.
    [[nodiscard]] status connect(const char* ipv4, std::uint16_t port, int timeout_ms) noexcept;
    [[nodiscard]] status reconnect(int timeout_ms) noexcept;
    void close() noexcept;
    [[nodiscard]] bool connected() const noexcept
    {
        return m_fd >= 0;
    }
    // Waits up to timeout_ms for the socket to become writable when the sink is waiting for it.
    // Returns true if a notification was issued.
    bool service(int timeout_ms) noexcept;
    [[nodiscard]] sinks::transport transport() noexcept;
    [[nodiscard]] socket_stats stats() const noexcept
    {
        return m_stats;
    }

private:
    static std::size_t write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept;
    void fail() noexcept;

    int m_fd = -1;
    char m_host[16] = {};
    std::uint16_t m_port = 0;
    bool m_want_writable = false;
    sinks::stream_sink* m_sink = nullptr;
    socket_stats m_stats{};
};

// Text writer for clio::sinks::text_sink writing to a file descriptor (ctx points to an int).
// Uses write(2) directly, never stdio, so it cannot loop through a stdio bridge. It may block
// if the descriptor is blocking (a terminal normally is).
status fd_text_write(void* ctx, const char* text, std::size_t len) noexcept;

} // namespace clio::adapters
