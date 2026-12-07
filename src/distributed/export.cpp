// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/export.hpp"

namespace clio::distributed
{

status emit_span(log::logger& l, const ::clio::detail::site& s, const span_context& ctx) noexcept
{
    if (!ctx.valid())
    {
        return status::invalid_argument;
    }
    return l.emit(s, k_op_distributed_span, bytes_arg{ctx.trace.bytes, sizeof ctx.trace.bytes},
                  ctx.span.value(), ctx.parent.value(),
                  static_cast<std::uint32_t>(ctx.flags & k_known_flags));
}

} // namespace clio::distributed
