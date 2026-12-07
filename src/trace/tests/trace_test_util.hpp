// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern "C" const std::uint8_t __start_clio_dict[]; // NOLINT
extern "C" const std::uint8_t __stop_clio_dict[];  // NOLINT

namespace clio_test
{

struct decoded_arg
{
    clio::wire::tag t;
    std::uint64_t u = 0;
    std::int64_t s = 0;
    std::string b;
};

struct decoded
{
    clio::wire::header h;
    clio::wire::optional_fields opt;
    std::vector<decoded_arg> args;

    [[nodiscard]] std::uint64_t u(std::size_t i) const
    {
        return args.at(i).u;
    }
};

inline std::vector<decoded> drain(clio::buffer::mpsc_ring& ring)
{
    std::vector<decoded> out;
    for (;;)
    {
        auto v = ring.peek();
        if (v.data == nullptr)
        {
            break;
        }
        clio::wire::parsed_record p{};
        EXPECT_EQ(clio::wire::parse_record({v.data, v.size}, p), clio::status::ok);
        decoded d{p.h, p.opt, {}};
        clio::wire::reader r(p.args.data, p.args.size);
        for (unsigned i = 0; i < p.h.argc; ++i)
        {
            clio::wire::arg_value a;
            EXPECT_EQ(clio::wire::read_arg(r, a), clio::status::ok);
            decoded_arg da{a.t, a.u, a.s, {}};
            if (a.b.data != nullptr)
            {
                da.b.assign(reinterpret_cast<const char*>(a.b.data), a.b.size);
            }
            d.args.push_back(da);
        }
        EXPECT_EQ(r.remaining(), 0U);
        out.push_back(d);
        ring.pop();
    }
    return out;
}

struct dict_entry
{
    std::uint8_t kind;
    std::uint8_t level;
    std::string module;
    std::string text;
    std::string signature;
    std::string fields;
};

inline bool find_dict(std::uint32_t id, dict_entry& out)
{
    const std::uint8_t* p = __start_clio_dict;
    while (p + 17 <= __stop_clio_dict)
    {
        if (std::memcmp(p, "CLD1", 4) != 0)
        {
            ++p;
            continue;
        }
        const auto len = static_cast<std::uint16_t>(p[4] | (p[5] << 8));
        std::uint32_t eid = 0;
        std::memcpy(&eid, p + 8, 4);
        if (eid == id)
        {
            const char* s = reinterpret_cast<const char*>(p + 17);
            out.kind = p[6];
            out.level = p[7];
            out.module = s;
            s += out.module.size() + 1;
            out.text = s;
            s += out.text.size() + 1;
            s += std::strlen(s) + 1; // file
            out.signature = s;
            s += out.signature.size() + 1;
            out.fields = s;
            return true;
        }
        p += len;
    }
    return false;
}

// Independent identity computation from docs/EVENT_FORMAT.md, "Identities".
inline std::uint32_t expected_event_id(std::uint8_t kind, std::uint8_t level,
                                       const std::string& module, const std::string& text,
                                       const std::string& sig)
{
    std::string bytes;
    bytes.push_back(static_cast<char>(kind));
    bytes.push_back(static_cast<char>(level));
    bytes += module;
    bytes.push_back('\0');
    bytes += text;
    bytes.push_back('\0');
    bytes += sig;
    std::uint32_t h = 2166136261U;
    for (char c : bytes)
    {
        h ^= static_cast<std::uint8_t>(c);
        h *= 16777619U;
    }
    return h;
}

} // namespace clio_test
