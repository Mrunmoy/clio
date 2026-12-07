// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Configuration for this test binary (tests/CMakeLists.txt): module storage at DEBUG, module
// network at ERROR, global default INFO.

#define CLIO_MODULE_NAME storage
#include "clio/log.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

using namespace clio;

extern "C" const std::uint8_t __start_clio_dict[]; // NOLINT
extern "C" const std::uint8_t __stop_clio_dict[];  // NOLINT

namespace
{
int g_evaluations = 0;
int side_effect()
{
    return ++g_evaluations;
}

struct MacroTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[4096]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    log::filter flt;

    void SetUp() override
    {
        g_evaluations = 0;
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        log::install(&lg);
        log::install_filter(&flt);
    }
    void TearDown() override
    {
        log::install(nullptr);
        log::install_filter(nullptr);
    }
    std::uint32_t drain()
    {
        std::uint32_t n = 0;
        while (ring.peek().data != nullptr)
        {
            ring.pop();
            ++n;
        }
        return n;
    }
    wire::parsed_record first()
    {
        auto v = ring.peek();
        wire::parsed_record p{};
        EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
        return p;
    }
};

// Finds a dictionary entry by id; returns pointer to its format string or nullptr.
const char* find_text(std::uint32_t id)
{
    const std::uint8_t* p = __start_clio_dict;
    while (p + 17 <= __stop_clio_dict)
    {
        if (std::memcmp(p, "CLD1", 4) != 0)
        {
            ++p; // tolerate alignment padding between entries
            continue;
        }
        std::uint16_t len = static_cast<std::uint16_t>(p[4] | (p[5] << 8));
        std::uint32_t eid = 0;
        std::memcpy(&eid, p + 8, 4);
        if (eid == id)
        {
            const char* mod = reinterpret_cast<const char*>(p + 17);
            return mod + std::strlen(mod) + 1;
        }
        p += len;
    }
    return nullptr;
}
} // namespace

TEST_F(MacroTest, EnabledModuleLevelEmits)
{
    CLIO_DEBUG("Writing {} bytes", 512U);
    ASSERT_EQ(ring.stats().committed, 1U);
    auto p = first();
    EXPECT_EQ(p.h.lvl, CLIO_LEVEL_DEBUG);
    EXPECT_EQ(p.h.module, clio::module_id("storage"));
    EXPECT_STREQ(find_text(p.h.event_id), "Writing {} bytes");
}

TEST_F(MacroTest, BelowModuleLevelNotEvaluated)
{
    CLIO_TRACE("trace {}", side_effect());
    EXPECT_EQ(g_evaluations, 0);
    EXPECT_EQ(drain(), 0U);
}

TEST_F(MacroTest, OtherModuleAtErrorFiltersWarning)
{
    CLIO_LOG_M(network, WARNING, "link {}", side_effect());
    EXPECT_EQ(g_evaluations, 0);
    CLIO_LOG_M(network, ERROR, "link failed {}", side_effect());
    EXPECT_EQ(g_evaluations, 1);
    EXPECT_EQ(drain(), 1U);
}

TEST_F(MacroTest, UnregisteredModuleUsesGlobalDefault)
{
    CLIO_LOG_M(unregistered_mod, DEBUG, "dbg {}", side_effect());
    CLIO_LOG_M(unregistered_mod, INFO, "info {}", side_effect());
    EXPECT_EQ(g_evaluations, 1);
    EXPECT_EQ(drain(), 1U);
}

TEST_F(MacroTest, RuntimeFilterSkipsArgumentEvaluation)
{
#if CLIO_ENABLE_RUNTIME_FILTERING
    flt.set_global(level::error);
    CLIO_INFO("x {}", side_effect());
    EXPECT_EQ(g_evaluations, 0);
    EXPECT_EQ(drain(), 0U);
    ASSERT_EQ(flt.set_module(CLIO_MOD_IDX_storage, level::debug), status::ok);
    CLIO_INFO("x {}", side_effect());
    EXPECT_EQ(g_evaluations, 1);
    EXPECT_EQ(drain(), 1U);
    // Runtime configuration cannot enable a level that was compiled out.
    ASSERT_EQ(flt.set_module(CLIO_MOD_IDX_storage, level::trace), status::ok);
    CLIO_TRACE("t {}", side_effect());
    EXPECT_EQ(g_evaluations, 1);
#else
    GTEST_SKIP() << "runtime filtering compiled out";
#endif
}

TEST_F(MacroTest, StructuredEvent)
{
    unsigned size = 4096;
    unsigned block = 17;
    CLIO_EVENT(storage_write_started, size, block);
    auto p = first();
    EXPECT_EQ(p.h.k, wire::kind::event);
    EXPECT_EQ(p.h.argc, 2);
    EXPECT_STREQ(find_text(p.h.event_id), "storage_write_started");
}

TEST_F(MacroTest, SameStatementSameIdDifferentTypesDifferentId)
{
    for (int i = 0; i < 2; ++i)
    {
        CLIO_INFO("value {}", 1U);
    }
    CLIO_INFO("value {}", -1);
    auto v = ring.peek();
    wire::parsed_record a{};
    ASSERT_EQ(wire::parse_record({v.data, v.size}, a), status::ok);
    ring.pop();
    v = ring.peek();
    wire::parsed_record b{};
    ASSERT_EQ(wire::parse_record({v.data, v.size}, b), status::ok);
    ring.pop();
    v = ring.peek();
    wire::parsed_record c{};
    ASSERT_EQ(wire::parse_record({v.data, v.size}, c), status::ok);
    EXPECT_EQ(a.h.event_id, b.h.event_id);
    EXPECT_NE(a.h.event_id, c.h.event_id);
}

TEST_F(MacroTest, NoLoggerInstalledCountsDrops)
{
    log::install(nullptr);
    const auto before = log::dropped_without_logger();
    CLIO_ERROR("nobody listening");
    EXPECT_EQ(log::dropped_without_logger(), before + 1);
}

TEST(Macros, CompileTimeQuery)
{
    static_assert(CLIO_LOG_ENABLED(storage, DEBUG));
    static_assert(!CLIO_LOG_ENABLED(storage, TRACE));
    static_assert(!CLIO_LOG_ENABLED(network, WARNING));
    static_assert(CLIO_LOG_ENABLED(network, ERROR));
    SUCCEED();
}

TEST_F(MacroTest, RuntimeSamplingSkipsArgumentEvaluation)
{
#if CLIO_ENABLE && CLIO_ENABLE_RUNTIME_FILTERING
    ASSERT_EQ(flt.set_module_sample(CLIO_MOD_IDX_storage, 3), status::ok);
    for (int i = 0; i < 6; ++i)
    {
        CLIO_INFO("sampled {}", side_effect());
    }
    EXPECT_EQ(g_evaluations, 2);
    EXPECT_EQ(drain(), 2U);
#else
    GTEST_SKIP() << "runtime filtering compiled out";
#endif
}

