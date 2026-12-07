// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Profile record export through a logger (target clio::profile_export, depends on clio::log).
//
// One Profile record (docs/EVENT_FORMAT.md, kind 9) per measured scope:
//   u scope_id, u calls, u inclusive_ticks, u exclusive_ticks, u max_inclusive_ticks
// scope_id and event_id are both the scope identity (dictionary kind 9). Ticks are in the
// profiler clock's domain; the record's timestamp (if the logger has a clock) is the export
// time. Call from the profiler's owning context (see profiler.hpp): the logger then stamps the
// record with that context's id.

#pragma once

#include "clio/log/logger.hpp"
#include "clio/profile/profiler.hpp"

namespace clio::profile
{

status export_scope(log::logger& l, const scope_entry& e) noexcept;

struct export_result
{
    std::uint32_t exported = 0;
    std::uint32_t failed = 0;
};

export_result export_all(log::logger& l, const profiler& p) noexcept;

} // namespace clio::profile
