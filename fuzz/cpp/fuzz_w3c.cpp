// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// W3C Trace Context: traceparent and tracestate parsing over arbitrary header text.

#include "clio/distributed/w3c.hpp"

#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::string_view in(reinterpret_cast<const char*>(data), size);
    clio::distributed::traceparent tp{};
    if (clio::distributed::parse_traceparent(in, tp) == clio::status::ok)
    {
        (void)clio::distributed::to_remote_context(tp);
    }
    static clio::distributed::tracestate ts;
    ts.clear();
    (void)ts.parse(in);
    const std::size_t half = size / 2;
    const std::string_view fields[2] = {in.substr(0, half), in.substr(half)};
    ts.clear();
    (void)ts.parse(fields, 2);
    return 0;
}
