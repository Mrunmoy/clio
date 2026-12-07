// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// RFC 5424 parser, timestamp parser, PARAM-VALUE unescaping and RFC 6587 octet counting.

#include "clio/syslog/parser.hpp"

#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::string_view in(reinterpret_cast<const char*>(data), size);
    clio::syslog::parsed_message m{};
    (void)clio::syslog::parse(in, m);
    clio::syslog::parsed_timestamp ts{};
    (void)clio::syslog::parse_timestamp(in, ts);
    char buf[512];
    std::size_t len = 0;
    if (clio::syslog::unescape_param_value(in, buf, sizeof(buf), len) == clio::status::ok &&
        len > sizeof(buf))
    {
        __builtin_trap();
    }
    std::string_view rest = in;
    for (int i = 0; i < 16 && !rest.empty(); ++i)
    {
        std::string_view msg;
        std::size_t used = 0;
        if (clio::syslog::parse_octet_counted(rest, msg, used, 4096) != clio::status::ok)
        {
            break;
        }
        if (used == 0 || used > rest.size() || msg.size() > used)
        {
            __builtin_trap();
        }
        (void)clio::syslog::parse(msg, m);
        rest.remove_prefix(used);
    }
    return 0;
}
