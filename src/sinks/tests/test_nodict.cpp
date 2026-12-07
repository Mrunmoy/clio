// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Linked without any instrumented call site: the image has no clio_dict section, so the weak
// __start_clio_dict / __stop_clio_dict references resolve to null and lookups fall back to ids.

#include "clio/sinks/dictionary.hpp"
#include "clio/sinks/text_format.hpp"

#include <gtest/gtest.h>

#include <string>

using namespace clio;
using namespace clio::sinks;

TEST(NoDictionary, LinkedSectionIsAbsentAndFormattingFallsBack)
{
    const dictionary d = dictionary::linked();
    EXPECT_TRUE(d.empty());
    dict_entry e{};
    EXPECT_EQ(d.find(0x12345678, e), status::not_found);

    std::uint8_t rec[64];
    wire::writer w(rec, sizeof rec);
    wire::header h{};
    h.k = wire::kind::log;
    h.lvl = 5;
    h.argc = 1;
    h.module = 0x0102;
    h.event_id = 0x12345678;
    h.body_len = 2;
    wire::write_header(w, h);
    w.u8(0x02);
    w.uleb(9);
    wire::parsed_record p{};
    ASSERT_EQ(wire::parse_record({rec, w.size()}, p), status::ok);
    char buf[96];
    text_buffer out(buf, sizeof buf);
    format_options o;
    EXPECT_EQ(format_record(p, d, o, out), status::ok);
    EXPECT_EQ(std::string(out.view()), "ERROR module#0x0102: log 0x12345678 [9]\n");
}
