// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Sink that renders records as text lines on the device (format_record) and hands each line to
// an injected text writer (UART, semihosting, a file descriptor...).
//
// The writer is called synchronously from the consumer context with one complete line. It must
// not block; it returns ok, would_block/no_space (the line is counted dropped) or another
// status (counted failed). A writer must not print through a stdio stream that is itself
// bridged into Clio (see docs/COMPATIBILITY.md), or every line would be logged again.

#pragma once

#include "clio/sinks/dictionary.hpp"
#include "clio/sinks/sink.hpp"
#include "clio/sinks/text_format.hpp"

#include <cstddef>

namespace clio::sinks
{

struct text_writer
{
    status (*write)(void* ctx, const char* text, std::size_t len) noexcept = nullptr;
    void* ctx = nullptr;
};

class text_sink final : public sink
{
public:
    // buffer: caller-owned line buffer (lines longer than size are truncated).
    // dict: dictionary to use; nullptr selects dictionary::linked().
    [[nodiscard]] status init(const text_writer& w, char* buffer, std::size_t size,
                              const dictionary* dict = nullptr,
                              const format_options& opt = {}) noexcept;

    status consume(const wire::parsed_record& rec, bytes_view raw) noexcept override;

private:
    text_writer m_writer{};
    char* m_buf = nullptr;
    std::size_t m_size = 0;
    dictionary m_dict{};
    format_options m_opt{};
};

} // namespace clio::sinks
