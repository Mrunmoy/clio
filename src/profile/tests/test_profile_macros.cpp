// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#define CLIO_MODULE_NAME storage
#include "clio/profile.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

extern "C" const std::uint8_t __start_clio_dict[]; // NOLINT
extern "C" const std::uint8_t __stop_clio_dict[];  // NOLINT

using namespace clio;
using namespace clio::profile;

namespace
{
std::uint64_t g_t = 0;
int g_reads = 0;
std::uint64_t clk(void*) noexcept
{
    ++g_reads;
    return g_t;
}

void leaf()
{
    CLIO_PROFILE_SCOPE("leaf");
    g_t += 5;
}

void outer()
{
    CLIO_PROFILE_SCOPE("outer");
    g_t += 10;
    leaf();
    g_t += 1;
}

bool dict_text(std::uint32_t id, std::string& text, std::string& sig)
{
    for (const std::uint8_t* p = __start_clio_dict; p + 17 <= __stop_clio_dict;)
    {
        if (std::memcmp(p, "CLD1", 4) != 0)
        {
            ++p;
            continue;
        }
        std::uint32_t eid = 0;
        std::memcpy(&eid, p + 8, 4);
        if (eid == id && p[6] == 9)
        {
            const char* s = reinterpret_cast<const char*>(p + 17);
            s += std::strlen(s) + 1;
            text = s;
            s += text.size() + 1;
            s += std::strlen(s) + 1;
            sig = s;
            return true;
        }
        p += p[4] | (p[5] << 8);
    }
    return false;
}

profiler* g_resolved = nullptr;
profiler* resolve(void* ctx) noexcept
{
    EXPECT_EQ(ctx, &g_resolved);
    return g_resolved;
}

struct ProfileMacroTest : ::testing::Test
{
    scope_entry table[8];
    frame stack[4];
    profiler p;
    clock_source c{&clk, nullptr, {}};
    void SetUp() override
    {
        ASSERT_EQ(p.init(table, 8, stack, 4, &c), status::ok);
        install(&p);
        set_enabled(true);
        g_t = 0;
        g_reads = 0;
    }
    void TearDown() override
    {
        install(nullptr);
        set_enabled(true);
    }
};
} // namespace

TEST_F(ProfileMacroTest, ScopesAggregateWithDictionaryIdentity)
{
    outer();
    outer();
    std::size_t found = 0;
    for (std::size_t i = 0; i < p.capacity(); ++i)
    {
        scope_entry e;
        if (p.read(i, e) != status::ok)
        {
            continue;
        }
        ++found;
        std::string text;
        std::string sig;
        ASSERT_TRUE(dict_text(e.id, text, sig));
        EXPECT_EQ(sig, "uuuuu");
        EXPECT_EQ(text, e.name);
        EXPECT_EQ(e.module_id, module_id("storage"));
        EXPECT_EQ(e.calls, 2U);
        if (text == "outer")
        {
            EXPECT_EQ(e.inclusive, 32U);
            EXPECT_EQ(e.exclusive, 22U);
        }
        else
        {
            EXPECT_EQ(e.inclusive, 10U);
        }
    }
    EXPECT_EQ(found, 2U);
}

TEST_F(ProfileMacroTest, RuntimeDisabledReadsNoClock)
{
    set_enabled(false);
    outer();
    EXPECT_EQ(g_reads, 0);
    set_enabled(true);
    install(nullptr);
    outer();
    EXPECT_EQ(g_reads, 0);
}

TEST_F(ProfileMacroTest, ResolverSelectsPerContextProfiler)
{
    scope_entry t2[4];
    frame s2[2];
    profiler other;
    ASSERT_EQ(other.init(t2, 4, s2, 2, &c), status::ok);
    g_resolved = &other;
    set_resolver(&resolve, &g_resolved);
    leaf();
    std::size_t n = 0;
    for (std::size_t i = 0; i < other.capacity(); ++i)
    {
        scope_entry e;
        n += other.read(i, e) == status::ok ? 1U : 0U;
    }
    EXPECT_EQ(n, 1U);
    g_resolved = nullptr;
    leaf(); // resolver returns nullptr: nothing measured
    EXPECT_EQ(g_reads, 2);
    static_assert(CLIO_PROFILE_ENABLED(storage));
}
