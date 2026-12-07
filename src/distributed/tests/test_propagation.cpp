// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Propagation through injected carriers (HTTP-like case-insensitive headers and a UART-style
// line protocol), following W3C Trace Context section 4 processing.

#include "clio/distributed/w3c.hpp"
#include "test_rng.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <string>

using namespace clio;
using namespace clio::distributed;

namespace
{
std::string lower(std::string_view s)
{
    std::string r(s);
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return r;
}

// Header map with case-insensitive names (3.2.1, 3.3.1).
struct header_map
{
    std::map<std::string, std::string> h;
    static status set(void* ctx, std::string_view k, std::string_view v) noexcept
    {
        static_cast<header_map*>(ctx)->h[std::string(k)] = std::string(v);
        return status::ok;
    }
    static status get(void* ctx, std::string_view k, char* dst, std::size_t cap,
                      std::size_t& len) noexcept
    {
        for (const auto& [name, value] : static_cast<header_map*>(ctx)->h)
        {
            if (lower(name) == lower(k))
            {
                if (value.size() > cap)
                {
                    return status::no_space;
                }
                std::memcpy(dst, value.data(), value.size());
                len = value.size();
                return status::ok;
            }
        }
        return status::not_found;
    }
    carrier as_carrier()
    {
        return {&set, &get, this};
    }
};

// "key:value\n" lines in a fixed byte buffer, as a UART or USB frame might carry them.
struct line_frame
{
    char buf[1024]{};
    std::size_t used = 0;
    static status set(void* ctx, std::string_view k, std::string_view v) noexcept
    {
        auto* f = static_cast<line_frame*>(ctx);
        if (f->used + k.size() + v.size() + 2 > sizeof f->buf)
        {
            return status::no_space;
        }
        std::memcpy(f->buf + f->used, k.data(), k.size());
        f->used += k.size();
        f->buf[f->used++] = ':';
        std::memcpy(f->buf + f->used, v.data(), v.size());
        f->used += v.size();
        f->buf[f->used++] = '\n';
        return status::ok;
    }
    static status get(void* ctx, std::string_view k, char* dst, std::size_t cap,
                      std::size_t& len) noexcept
    {
        auto* f = static_cast<line_frame*>(ctx);
        std::string_view all(f->buf, f->used);
        while (!all.empty())
        {
            const std::size_t nl = all.find('\n');
            const std::string_view line = all.substr(0, nl);
            const std::size_t colon = line.find(':');
            if (line.substr(0, colon) == k)
            {
                const std::string_view v = line.substr(colon + 1);
                if (v.size() > cap)
                {
                    return status::no_space;
                }
                std::memcpy(dst, v.data(), v.size());
                len = v.size();
                return status::ok;
            }
            all.remove_prefix(nl + 1);
        }
        return status::not_found;
    }
    carrier as_carrier()
    {
        return {&set, &get, this};
    }
};
} // namespace

TEST(Propagation, InjectExtractRoundTripOverHeaders)
{
    clio_test::seeded_rng rng(5);
    span_context local;
    ASSERT_EQ(start_root(rng.source(), true, local), status::ok);
    tracestate ts;
    ASSERT_EQ(ts.set("clio", "dev42"), status::ok);
    header_map hm;
    ASSERT_EQ(inject(hm.as_carrier(), local, &ts), status::ok);
    EXPECT_EQ(hm.h.count("traceparent"), 1U); // lowercase names on output
    EXPECT_EQ(hm.h["tracestate"], "clio=dev42");

    span_context remote;
    tracestate got;
    ASSERT_EQ(extract(hm.as_carrier(), remote, &got), status::ok);
    EXPECT_TRUE(remote.remote);
    EXPECT_EQ(remote.trace, local.trace);
    EXPECT_EQ(remote.span, local.span);
    EXPECT_TRUE(remote.sampled());
    ASSERT_EQ(got.size(), 1U);
    // 4.3: the receiver continues the trace with a new span whose parent is the caller's span.
    span_context child;
    ASSERT_EQ(start_child(rng.source(), remote, child), status::ok);
    EXPECT_EQ(child.trace, local.trace);
    EXPECT_EQ(child.parent, local.span);
}

TEST(Propagation, Sec3_2_1_HeaderNamesAnyCase)
{
    header_map hm;
    hm.h["TraceParent"] = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
    hm.h["TRACESTATE"] = "rojo=00f067aa0ba902b7";
    span_context c;
    tracestate ts;
    ASSERT_EQ(extract(hm.as_carrier(), c, &ts), status::ok);
    EXPECT_EQ(ts.size(), 1U);
}

TEST(Propagation, Sec4_2_TracestateWithoutTraceparentDiscarded)
{
    header_map hm;
    hm.h["tracestate"] = "rojo=1";
    span_context c;
    tracestate ts;
    ASSERT_EQ(ts.parse("stale=1"), status::ok);
    EXPECT_EQ(extract(hm.as_carrier(), c, &ts), status::not_found);
    EXPECT_EQ(ts.size(), 0U);
}

TEST(Propagation, Sec4_3_InvalidTraceparentDropsTracestate)
{
    header_map hm;
    hm.h["traceparent"] = "00-00000000000000000000000000000000-00f067aa0ba902b7-01";
    hm.h["tracestate"] = "rojo=1";
    span_context c;
    tracestate ts;
    EXPECT_EQ(extract(hm.as_carrier(), c, &ts), status::invalid_argument);
    EXPECT_EQ(ts.size(), 0U);
}

TEST(Propagation, Sec3_3_InvalidTracestateDoesNotAffectTraceparent)
{
    header_map hm;
    hm.h["traceparent"] = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00";
    hm.h["tracestate"] = "Invalid Key=1";
    span_context c;
    tracestate ts;
    ASSERT_EQ(extract(hm.as_carrier(), c, &ts), status::ok);
    EXPECT_TRUE(c.valid());
    EXPECT_EQ(ts.size(), 0U);
}

TEST(Propagation, OversizedTraceparentRejected)
{
    header_map hm;
    hm.h["traceparent"] =
        "cc-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-" + std::string(400, 'x');
    span_context c;
    EXPECT_EQ(extract(hm.as_carrier(), c), status::invalid_argument);
}

TEST(Propagation, LineFrameCarrierForSerialTransport)
{
    clio_test::seeded_rng rng(6);
    span_context local;
    ASSERT_EQ(start_root(rng.source(), false, local), status::ok);
    line_frame f;
    ASSERT_EQ(inject(f.as_carrier(), local), status::ok);
    EXPECT_EQ(std::string_view(f.buf, f.used).find("tracestate"), std::string_view::npos);
    span_context remote;
    ASSERT_EQ(extract(f.as_carrier(), remote), status::ok);
    EXPECT_EQ(remote.trace, local.trace);
    EXPECT_FALSE(remote.sampled());
    EXPECT_EQ(inject(f.as_carrier(), span_context{}), status::invalid_argument);
    EXPECT_EQ(inject(carrier{}, local), status::unsupported);
}
