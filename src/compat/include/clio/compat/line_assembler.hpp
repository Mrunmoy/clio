// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Bounded line assembly for byte-stream bridges (stdio, iostream).
//
// Bytes are collected in a caller-owned buffer and handed to `emit` one line at a time, without
// the terminating '\n'. A line longer than the buffer is emitted in buffer-sized pieces, each
// marked `continued`; the rest of the line follows in the next piece. Not thread-safe: callers
// serialise access (the bridges use a try-lock). No allocation; O(bytes).

#pragma once

#include <cstddef>
#include <string_view>

namespace clio::compat
{

class line_assembler
{
public:
    using emit_fn = void (*)(void* ctx, std::string_view line, bool continued) noexcept;

    constexpr line_assembler(char* buffer, std::size_t capacity) noexcept
        : m_buf(buffer)
        , m_cap(capacity)
    {
    }

    void write(const char* data, std::size_t n, emit_fn emit, void* ctx) noexcept
    {
        if (m_buf == nullptr || m_cap == 0)
        {
            return;
        }
        for (std::size_t i = 0; i < n; ++i)
        {
            const char c = data[i];
            if (c == '\n')
            {
                emit(ctx, {m_buf, m_len}, false);
                m_len = 0;
                continue;
            }
            if (m_len == m_cap)
            {
                emit(ctx, {m_buf, m_len}, true);
                m_len = 0;
            }
            m_buf[m_len++] = c;
        }
    }

    // Emits a pending partial line (marked continued). Returns true if something was emitted.
    bool flush(emit_fn emit, void* ctx) noexcept
    {
        if (m_len == 0)
        {
            return false;
        }
        emit(ctx, {m_buf, m_len}, true);
        m_len = 0;
        return true;
    }

    [[nodiscard]] std::size_t pending() const noexcept
    {
        return m_len;
    }

private:
    char* m_buf;
    std::size_t m_cap;
    std::size_t m_len = 0;
};

} // namespace clio::compat
