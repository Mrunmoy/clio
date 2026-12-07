// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Emergency text output of a crash record through an injected polled character sink.
//
// No logging infrastructure, no locks, no heap. put_char must be callable with interrupts masked
// from fault context (typically a polled UART transmit). The text is generated from the binary
// record, so a retained record can be printed again after reboot.
//
// Format (parseable by Elysium tools/crash_monitor.py): "=== CRASH DUMP BEGIN ===", "Fault: ...",
// "Registers:" with lines "  PC  : 08000ABC", "Fault Status:", "Decoded:" with "  -> NAME: text",
// then "=== CRASH DUMP END ===". See docs/CRASH_CAPTURE.md.

#pragma once

#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

struct emergency_output
{
    void (*put_char)(void* ctx, char c) noexcept = nullptr;
    void (*flush)(void* ctx) noexcept = nullptr; // optional; called once at the end of a dump
    void* ctx = nullptr;
    std::uint32_t budget = 16384; // maximum characters per dump, END marker included

    [[nodiscard]] bool valid() const noexcept
    {
        return put_char != nullptr;
    }
};

// Text dump of `record`. A record that fails validation prints the markers and "Record: corrupt".
// Returns the number of characters emitted. Fault-context safe.
std::size_t write_text(bytes_view record, const emergency_output& out) noexcept;

// Hex transport of the raw record between "=== CRASH RECORD BEGIN ===" and
// "=== CRASH RECORD END ===", 32 bytes per line, uppercase. Fault-context safe.
std::size_t write_hex(bytes_view record, const emergency_output& out) noexcept;

} // namespace clio::crash
