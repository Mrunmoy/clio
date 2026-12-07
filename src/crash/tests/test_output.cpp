// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Text dump tests. The first group ports the intent of Elysium test/kernel/test_crash_dump.cpp:
// markers, fault name, register lines in the crash_monitor.py format, fault status lines,
// EXC_RETURN, thread context (named, multi-digit id, none) and stack info. The input goes through
// the real path: synthetic Cortex-M entry -> decode_cortex_m -> handle_fault -> write_text.

#include "clio/crash/armv7a.hpp"
#include "clio/crash/capture.hpp"
#include "clio/crash/cortex_m.hpp"
#include "clio/crash/decode.hpp"
#include "clio/crash/output.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace clio;
using namespace clio::crash;

namespace
{
constexpr std::uint32_t k_base = 0x20000000U;

struct DumpTest : ::testing::Test
{
    alignas(8) std::uint8_t ram[0x400]{};
    alignas(8) std::uint8_t retained[4096]{};
    memory_region region{k_base, sizeof ram, ram};
    emergency_store store;
    capture_config cfg;
    std::string out;
    std::vector<std::uint8_t> record;
    std::uint32_t thread_id = 0;
    const char* thread_name = nullptr;
    bool have_thread = false;
    int flushes = 0;

    static void put(void* ctx, char c) noexcept
    {
        static_cast<DumpTest*>(ctx)->out.push_back(c);
    }
    static void flush(void* ctx) noexcept
    {
        ++static_cast<DumpTest*>(ctx)->flushes;
    }
    static bool keep(void* ctx, const crash_event& ev) noexcept
    {
        auto* t = static_cast<DumpTest*>(ctx);
        t->record.assign(ev.record.data, ev.record.data + ev.record.size);
        return false;
    }

    void SetUp() override
    {
        store_config sc;
        sc.retained = {retained, sizeof retained};
        sc.slots_per_core = 4;
        ASSERT_EQ(store.attach(sc), status::ok);
        cfg.store = &store;
        cfg.regions = {&region, 1};
        cfg.output.put_char = &put;
        cfg.output.flush = &flush;
        cfg.output.ctx = this;
        cfg.on_crash = &keep;
        cfg.on_crash_ctx = this;
        cfg.os_ctx = this;
        cfg.context_name = [](void* ctx, std::uint32_t, char* dst, std::size_t cap) noexcept
        {
            const char* n = static_cast<DumpTest*>(ctx)->thread_name;
            std::size_t i = 0;
            for (; n != nullptr && i < cap && n[i] != '\0'; ++i)
            {
                dst[i] = n[i];
            }
            return i;
        };
        install(&cfg);
    }
    void TearDown() override
    {
        install(nullptr);
    }

    void with_thread(const char* name, std::uint32_t id)
    {
        thread_name = name;
        thread_id = id;
        cfg.context.ctx = this;
        cfg.context.context_id = [](void* ctx) noexcept
        { return static_cast<DumpTest*>(ctx)->thread_id; };
        install(&cfg);
    }

    // Equivalent of Elysium's fault_handler_c(stack_frame, exc_return).
    void fault(const std::uint32_t (&f)[8], std::uint32_t exc_return,
               const cortex_m_fault_regs& fr = {}, std::uint32_t ipsr = 3)
    {
        std::memcpy(ram + 0x100, f, sizeof f);
        cortex_m_entry e{};
        e.exc_return = exc_return;
        e.psp = k_base + 0x100;
        e.msp = k_base + 0x100;
        e.ipsr = ipsr;
        fault_report r;
        decode_cortex_m(arch_id::armv7em, e, &fr, cfg.regions, r);
        handle_fault(r);
    }
    bool has(const char* s) const
    {
        return out.find(s) != std::string::npos;
    }
};
} // namespace

TEST_F(DumpTest, ContainsBeginEndMarkers)
{
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("=== CRASH DUMP BEGIN ==="));
    EXPECT_TRUE(has("=== CRASH DUMP END ==="));
    EXPECT_LT(out.find("BEGIN"), out.find("END"));
    EXPECT_EQ(flushes, 1);
}

TEST_F(DumpTest, PrintsFaultType)
{
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("Fault: HardFault\r\n"));
}

TEST_F(DumpTest, PrintsRegisters)
{
    fault({0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}, 0xFFFFFFFD);
    EXPECT_TRUE(has("PC  : 00000077"));
    EXPECT_TRUE(has("LR  : 00000066"));
    EXPECT_TRUE(has("R0  : 00000011"));
    EXPECT_TRUE(has("R1  : 00000022"));
    EXPECT_TRUE(has("R2  : 00000033"));
    EXPECT_TRUE(has("R3  : 00000044"));
    EXPECT_TRUE(has("R12 : 00000055"));
    EXPECT_TRUE(has("xPSR: 00000088"));
    EXPECT_TRUE(has("SP  : 20000120")); // pre-exception SP
}

TEST_F(DumpTest, HexFormattingOfExtremeValues)
{
    fault({0, 0xFFFFFFFFU, 0xDEADBEEFU, 0x42, 0, 0, 0, 0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("R0  : 00000000"));
    EXPECT_TRUE(has("R1  : FFFFFFFF"));
    EXPECT_TRUE(has("R2  : DEADBEEF"));
    EXPECT_TRUE(has("R3  : 00000042"));
}

TEST_F(DumpTest, PrintsFaultStatusRegistersAndDecodedBits)
{
    cortex_m_fault_regs fr;
    fr.cfsr = 0x00008200;
    fr.hfsr = 0x40000000;
    fr.mmfar = 0;
    fr.bfar = 0xCCCCCCCC;
    fault({0}, 0xFFFFFFFD, fr);
    EXPECT_TRUE(has("CFSR : 00008200"));
    EXPECT_TRUE(has("HFSR : 40000000"));
    EXPECT_TRUE(has("BFAR : CCCCCCCC"));
    EXPECT_TRUE(has("  -> FORCED: Escalated to HardFault\r\n"));
    EXPECT_TRUE(has("  -> PRECISERR: Precise data bus error\r\n"));
    EXPECT_TRUE(has("  -> BFARVALID: BFAR = CCCCCCCC\r\n"));
    EXPECT_TRUE(has("Fault address: CCCCCCCC (BFAR)"));
    EXPECT_LT(out.find("FORCED"), out.find("PRECISERR")); // HFSR decoded before CFSR
}

TEST_F(DumpTest, MlsperrDecodedOnArmv7emOnly)
{
    cortex_m_fault_regs fr;
    fr.cfsr = cfsr::mlsperr | cfsr::divbyzero;
    fault({0}, 0xFFFFFFFD, fr, 6);
    EXPECT_TRUE(has("  -> MLSPERR: Lazy FP stacking error (MemManage)"));
    EXPECT_TRUE(has("  -> DIVBYZERO: Divide by zero"));
}

TEST_F(DumpTest, PrintsExcReturnLast)
{
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("EXC_RETURN: FFFFFFFD\r\n=== CRASH DUMP END ==="));
}

TEST_F(DumpTest, PrintsThreadContext)
{
    with_thread("test-thread", 0);
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("Thread: test-thread (id=0)"));
}

TEST_F(DumpTest, PrintsMultiDigitThreadId)
{
    with_thread("test-thread", 12);
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("(id=12)"));
}

TEST_F(DumpTest, PrintsNoneWhenNoThread)
{
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("Thread: (none)"));
}

TEST_F(DumpTest, PrintsStackInfo)
{
    fault({0}, 0xFFFFFFFD);
    EXPECT_TRUE(has("Stack: base=20000000 limit=20000400 sp=20000120"));
    EXPECT_TRUE(has("Stack snapshot: start=20000100 bytes=256"));
}

// Elysium tools/crash_monitor.py extracts PC/LR with this regex, line by line.
TEST_F(DumpTest, CrashMonitorRegexFindsPcAndLr)
{
    fault({0, 0, 0, 0, 0, 0x08000A34U, 0x08000ABCU, 0x01000000U}, 0xFFFFFFFD);
    const std::regex re(R"(^\s+(PC|LR)\s*:\s*([0-9A-Fa-f]{8})\s*$)");
    std::istringstream in(out);
    std::string line;
    std::vector<std::string> found;
    bool inside = false;
    while (std::getline(in, line))
    {
        inside = inside || line.find("=== CRASH DUMP BEGIN ===") != std::string::npos;
        std::smatch m;
        if (inside && std::regex_match(line, m, re))
        {
            found.push_back(m[1].str() + "=" + m[2].str());
        }
    }
    ASSERT_EQ(found.size(), 2U);
    EXPECT_EQ(found[0], "PC=08000ABC");
    EXPECT_EQ(found[1], "LR=08000A34");
}

TEST_F(DumpTest, BudgetTruncatesButKeepsEndMarker)
{
    cfg.output.budget = 120;
    install(&cfg);
    fault({0}, 0xFFFFFFFD);
    EXPECT_LE(out.size(), 120U);
    EXPECT_TRUE(has("=== CRASH DUMP END ===\r\n"));
}

TEST_F(DumpTest, CorruptRecordPrintsMarkers)
{
    const std::uint8_t junk[30] = {'C', 'L', 'C', 'R', 1};
    write_text({junk, sizeof junk}, cfg.output);
    EXPECT_TRUE(has("Record: corrupt"));
    EXPECT_TRUE(has("=== CRASH DUMP END ==="));
}

TEST_F(DumpTest, HexTransportRoundTrips)
{
    fault({1, 2, 3, 4, 5, 6, 7, 8}, 0xFFFFFFFD);
    ASSERT_FALSE(record.empty());
    out.clear();
    write_hex({record.data(), record.size()}, cfg.output);
    std::istringstream in(out);
    std::string line;
    std::vector<std::uint8_t> back;
    bool inside = false;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line == "=== CRASH RECORD BEGIN ===")
        {
            inside = true;
            continue;
        }
        if (line == "=== CRASH RECORD END ===")
        {
            break;
        }
        ASSERT_TRUE(inside);
        ASSERT_LE(line.size(), 64U);
        for (std::size_t i = 0; i + 1 < line.size(); i += 2)
        {
            back.push_back(static_cast<std::uint8_t>(std::stoul(line.substr(i, 2), nullptr, 16)));
        }
    }
    EXPECT_EQ(back, record);
}

TEST_F(DumpTest, Armv7aDecodedSection)
{
    armv7a_entry e{};
    e.kind = static_cast<std::uint8_t>(fault_kind::data_abort);
    e.banked_valid = 1;
    e.lr_exc = 0x60001008U;
    e.spsr = 0x600001D3U;
    armv7a_fault_regs fr;
    fr.dfsr = 0x801;
    fr.dfar = 0x60200001U;
    fault_report r;
    decode_armv7a(e, fr, r);
    handle_fault(r);
    EXPECT_TRUE(has("Fault: DataAbort"));
    EXPECT_TRUE(has("PC  : 60001000"));
    EXPECT_TRUE(has("  -> DFSR: Alignment fault (write)"));
    EXPECT_TRUE(has("  -> DFAR: 60200001\r\n"));
    EXPECT_TRUE(has("Fault address: 60200001 (DFAR)"));
}

TEST_F(DumpTest, CortexM7AbfsrAximTypeDecoded)
{
    EXPECT_STREQ(abfsr_aximtype_text(0U << 8U), "OKAY");
    EXPECT_STREQ(abfsr_aximtype_text(1U << 8U), "EXOKAY");
    EXPECT_STREQ(abfsr_aximtype_text(2U << 8U), "SLVERR");
    EXPECT_STREQ(abfsr_aximtype_text(3U << 8U), "DECERR");

    fault_report r;
    r.arch = arch_id::armv7em;
    r.kind = fault_kind::busfault;
    r.add_register(reg_m::pc, 0x08001000U);
    r.add_status(fsr_m::abfsr, (1U << 3U) | (2U << 8U)); // AXIM + SLVERR
    handle_fault(r);
    EXPECT_TRUE(has("  ABFSR: 00000208"));
    EXPECT_TRUE(has("  -> AXIM: Asynchronous fault on AXIM"));
    EXPECT_TRUE(has("  -> AXIMTYPE: SLVERR"));
}
