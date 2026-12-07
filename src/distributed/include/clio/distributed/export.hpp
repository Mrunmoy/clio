// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Distributed span Trace records (docs/EVENT_FORMAT.md, kind 4, op 40) through a logger
// (target clio::distributed_export, depends on clio::log):
//   u 40, B trace_id(16), u span_id, u parent_span_id, u flags
// span ids are the big-endian values of the 8 id bytes (span_id::value()), so their hex form
// equals the W3C text form; a root span has parent_span_id 0.
//
// Safe from any context in which the logger is safe (tasks and ISRs).

#pragma once

#include "clio/core/descriptor.hpp"
#include "clio/distributed/trace_context.hpp"
#include "clio/log/logger.hpp"

namespace clio::distributed
{

inline constexpr std::uint32_t k_op_distributed_span = 40;

template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using span_desc =
    ::clio::detail::descriptor<wire::kind::trace, Mod, CLIO_LEVEL_TRACE, Name, File, Line,
                               ::clio::detail::type_list<std::uint32_t, bytes_arg, std::uint64_t,
                                                         std::uint64_t, std::uint32_t>,
                               "op,trace_id,span_id,parent_span_id,flags">;

// invalid_argument for an invalid context; otherwise the logger's status.
status emit_span(log::logger& l, const ::clio::detail::site& s, const span_context& ctx) noexcept;

} // namespace clio::distributed
