// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/compat/line_assembler.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

using clio::compat::line_assembler;

namespace
{
struct out
{
    std::vector<std::string> pieces;
    std::vector<bool> continued;
    static void emit(void* c, std::string_view s, bool cont) noexcept
    {
        auto* self = static_cast<out*>(c);
        self->pieces.emplace_back(s);
        self->continued.push_back(cont);
    }
};

// Independent model: split the whole text at '\n', then cut each line into cap-sized pieces;
// every piece but the last of a line is "continued".
void model(const std::string& text, std::size_t cap, std::vector<std::string>& pieces,
           std::vector<bool>& cont, std::string& pending)
{
    std::size_t start = 0;
    for (;;)
    {
        const std::size_t nl = text.find('\n', start);
        const std::string line =
            text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        std::size_t off = 0;
        // A full buffer is emitted (continued) only when one more non-newline byte arrives.
        while (line.size() - off > cap)
        {
            pieces.push_back(line.substr(off, cap));
            cont.push_back(true);
            off += cap;
        }
        if (nl == std::string::npos)
        {
            pending = line.substr(off);
            return;
        }
        pieces.push_back(line.substr(off));
        cont.push_back(false);
        start = nl + 1;
    }
}
} // namespace

TEST(LineAssembler, SplitsAndCutsLikeModelForRandomChunking)
{
    std::mt19937 rng(11);
    for (int round = 0; round < 500; ++round)
    {
        const std::size_t cap = 1 + rng() % 12;
        std::string text;
        const std::size_t len = rng() % 200;
        for (std::size_t i = 0; i < len; ++i)
        {
            text.push_back(rng() % 5 == 0 ? '\n' : static_cast<char>('a' + rng() % 26));
        }
        std::vector<char> buf(cap);
        line_assembler la(buf.data(), cap);
        out o;
        std::size_t pos = 0;
        while (pos < text.size())
        {
            const std::size_t n = std::min<std::size_t>(1 + rng() % 9, text.size() - pos);
            la.write(text.data() + pos, n, &out::emit, &o);
            pos += n;
        }
        std::vector<std::string> mp;
        std::vector<bool> mc;
        std::string pending;
        model(text, cap, mp, mc, pending);
        ASSERT_EQ(o.pieces, mp) << "cap " << cap << " text " << text;
        ASSERT_EQ(o.continued, mc);
        ASSERT_EQ(la.pending(), pending.size());
        EXPECT_EQ(la.flush(&out::emit, &o), !pending.empty());
        if (!pending.empty())
        {
            EXPECT_EQ(o.pieces.back(), pending);
        }
    }
}

TEST(LineAssembler, ZeroCapacityAndNullBufferAreNoOps)
{
    char guard[2] = {'X', 'Y'};
    line_assembler zero_cap(guard, 0);
    out o;
    zero_cap.write("hello\nworld", 11, &out::emit, &o);
    EXPECT_FALSE(zero_cap.flush(&out::emit, &o));
    EXPECT_TRUE(o.pieces.empty());
    EXPECT_EQ(guard[0], 'X');
    EXPECT_EQ(guard[1], 'Y');

    line_assembler null_buf(nullptr, 16);
    null_buf.write("abc\n", 4, &out::emit, &o);
    EXPECT_FALSE(null_buf.flush(&out::emit, &o));
    EXPECT_TRUE(o.pieces.empty());
}
