// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// iostream bridge: a std::streambuf that turns output into Clio text records (module
// "iostream"), RAII helpers to point std::cout / std::clog / std::cerr at it, and an optional
// std::terminate hook. Nothing is redirected unless the application asks; nothing is declared
// in namespace std.
//
// Lines are assembled in a caller-owned buffer and emitted at '\n'; a line longer than the
// buffer is emitted in pieces. sync() (std::flush, std::endl, unitbuf streams such as std::cerr)
// does not cut a line: only '\n', a full buffer, emit_partial() or destruction emit pending
// bytes. Concurrent writers never block: the put area is disabled, so every character reaches
// overflow()/xsputn(), which take a try-lock; a writer that finds it taken emits its bytes as a
// separate record. Neither the streambuf nor the logger allocates; the ostream formatting in
// front of it may (locale facets, number formatting in libstdc++).

#pragma once

#include "clio/compat/line_assembler.hpp"
#include "clio/core/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <streambuf>

namespace clio::log
{
class logger;
}

namespace clio::compat
{

class log_streambuf final : public std::streambuf
{
public:
    // lg nullptr: the process-wide log::installed() logger at the time of each emit.
    log_streambuf(char* buffer, std::size_t capacity, level lvl,
                  log::logger* lg = nullptr) noexcept;
    ~log_streambuf() override;

    log_streambuf(const log_streambuf&) = delete;
    log_streambuf& operator=(const log_streambuf&) = delete;

    // Emits a pending partial line now.
    void emit_partial() noexcept;

    [[nodiscard]] std::uint32_t records() const noexcept
    {
        return m_records.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t dropped() const noexcept
    {
        return m_dropped.load(std::memory_order_relaxed);
    }

protected:
    int_type overflow(int_type ch) override;
    std::streamsize xsputn(const char_type* s, std::streamsize n) override;
    int sync() override;

private:
    void put(const char* s, std::size_t n) noexcept;
    static void emit(void* ctx, std::string_view line, bool continued) noexcept;

    line_assembler m_asm;
    bool m_unbuffered;
    level m_level;
    log::logger* m_logger;
    std::atomic<bool> m_busy{false};
    std::atomic<std::uint32_t> m_records{0};
    std::atomic<std::uint32_t> m_dropped{0};
};

// Points `stream` at `buf` for the lifetime of the object, then restores the previous buffer.
class stream_redirect
{
public:
    stream_redirect(std::ostream& stream, std::streambuf& buf) noexcept
        : m_stream(stream)
        , m_previous(stream.rdbuf(&buf))
    {
    }
    ~stream_redirect()
    {
        m_stream.rdbuf(m_previous);
    }
    stream_redirect(const stream_redirect&) = delete;
    stream_redirect& operator=(const stream_redirect&) = delete;

    [[nodiscard]] std::streambuf* previous() const noexcept
    {
        return m_previous;
    }

private:
    std::ostream& m_stream;
    std::streambuf* m_previous;
};

// Installs a std::terminate handler that records a critical text record ("std::terminate
// called") through `lg` (nullptr: the installed logger), then calls the handler that was
// installed before (std::abort if none). Returns the previous handler. Safe to call once at
// startup; the record goes into the ring, so a sink must still drain it (or a crash/flight
// recorder must capture the ring) for it to survive the abort.
std::terminate_handler install_terminate_hook(log::logger* lg = nullptr) noexcept;

} // namespace clio::compat
