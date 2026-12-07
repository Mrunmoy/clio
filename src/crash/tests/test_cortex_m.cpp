// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// decode_cortex_m() with synthetic exception frames in a mapped 32-bit address space (mocked:
// no exception entry, no SCB). Emulated exception entry is covered by tests/qemu/crash.

#include "clio/crash/cortex_m.hpp"
#include "clio/crash/decode.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <map>

using namespace clio;
using namespace clio::crash;

namespace
{
constexpr std::uint32_t k_base = 0x20000000U;
constexpr std::uint32_t k_exc_thread_psp = 0xFFFFFFFDU;
constexpr std::uint32_t k_exc_thread_msp = 0xFFFFFFF9U;
constexpr std::uint32_t k_exc_handler_msp = 0xFFFFFFF1U;
constexpr std::uint32_t k_exc_thread_psp_fp = 0xFFFFFFEDU;

struct CortexM : ::testing::Test
{
    alignas(8) std::uint8_t ram[0x400]{};
    memory_region region{k_base, sizeof ram, ram};
    region_list regions{&region, 1};
    cortex_m_entry e{};

    // Writes the 8-word basic frame at target address `at`.
    void frame(std::uint32_t at, std::uint32_t xpsr = 0x01000000U)
    {
        const std::uint32_t w[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x08000A35U, 0x08000ABCU, xpsr};
        std::memcpy(ram + (at - k_base), w, sizeof w);
    }
    void SetUp() override
    {
        for (std::uint32_t i = 0; i < 8; ++i)
        {
            e.r4_r11[i] = 0x40 + i;
        }
        e.exc_return = k_exc_thread_psp;
        e.msp = k_base + 0x3E0;
        e.psp = k_base + 0x100;
        e.control = 2;
        e.ipsr = 6;
    }
    static std::map<int, std::uint64_t> regs(const fault_report& r)
    {
        std::map<int, std::uint64_t> m;
        for (std::size_t i = 0; i < r.reg_count; ++i)
        {
            m[r.reg_ids[i]] = r.reg_values[i];
        }
        return m;
    }
};
} // namespace

TEST_F(CortexM, BasicFrameOnPsp)
{
    frame(e.psp);
    cortex_m_fault_regs fr;
    fr.cfsr = cfsr::divbyzero;
    fault_report r;
    decode_cortex_m(arch_id::armv7m, e, &fr, regions, r);
    EXPECT_EQ(r.kind, fault_kind::usagefault);
    EXPECT_EQ(r.flags, flag::frame_valid);
    auto m = regs(r);
    EXPECT_EQ(m[reg_m::pc], 0x08000ABCU);
    EXPECT_EQ(m[reg_m::lr], 0x08000A35U);
    EXPECT_EQ(m[0], 0x11U);
    EXPECT_EQ(m[3], 0x44U);
    EXPECT_EQ(m[reg_m::r12], 0x55U);
    EXPECT_EQ(m[reg_m::xpsr], 0x01000000U);
    // Pre-exception SP, not the frame address (Elysium reported the frame address).
    EXPECT_EQ(m[reg_m::sp], e.psp + k_basic_frame);
    EXPECT_EQ(r.sp, e.psp + k_basic_frame);
    EXPECT_TRUE(r.sp_valid);
    EXPECT_EQ(r.snapshot_start, e.psp);
    EXPECT_EQ(r.pc, 0x08000ABCU);
    for (int i = 0; i < 8; ++i)
    {
        EXPECT_EQ(m[reg_m::r4 + i], 0x40U + static_cast<unsigned>(i)); // r4-r11 captured
    }
    EXPECT_EQ(m[reg_m::exc_return], k_exc_thread_psp);
    EXPECT_EQ(m[reg_m::msp], e.msp);
    EXPECT_EQ(m[reg_m::psp], e.psp);
    EXPECT_EQ(m[reg_m::control], 2U);
    EXPECT_EQ(r.address_count, 0);
}

TEST_F(CortexM, MspSelectedByExcReturnBit2)
{
    for (std::uint32_t exc : {k_exc_thread_msp, k_exc_handler_msp})
    {
        e.exc_return = exc;
        e.msp = k_base + 0x200;
        frame(e.msp);
        fault_report r;
        decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
        EXPECT_EQ(regs(r)[reg_m::sp], k_base + 0x220U);
        EXPECT_EQ(r.snapshot_start, e.msp);
    }
}

TEST_F(CortexM, AlignmentPadFromXpsrBit9)
{
    frame(e.psp, 0x01000200U);
    fault_report r;
    decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
    EXPECT_EQ(regs(r)[reg_m::sp], e.psp + k_basic_frame + 4U);
}

TEST_F(CortexM, ExtendedFpuFrame)
{
    e.exc_return = k_exc_thread_psp_fp;
    frame(e.psp, 0x01000200U);
    fault_report r;
    decode_cortex_m(arch_id::armv7em, e, nullptr, regions, r);
    EXPECT_NE(r.flags & flag::fpu_frame, 0);
    EXPECT_NE(r.flags & flag::frame_valid, 0);
    EXPECT_EQ(regs(r)[reg_m::sp], e.psp + k_extended_frame + 4U);
    // The extended frame must fit inside the region too.
    e.psp = k_base + sizeof ram - 0x40;
    frame(e.psp);
    fault_report r2;
    decode_cortex_m(arch_id::armv7em, e, nullptr, regions, r2);
    EXPECT_EQ(r2.flags & flag::frame_valid, 0);
}

TEST_F(CortexM, Armv6mIgnoresFpuBitAndHasNoStatusRegisters)
{
    e.exc_return = k_exc_thread_psp_fp; // not architected on v6-M: treated as basic frame
    e.ipsr = 3;
    frame(e.psp);
    cortex_m_fault_regs fr;
    fr.cfsr = cfsr::bfarvalid;
    fault_report r;
    decode_cortex_m(arch_id::armv6m, e, &fr, regions, r);
    EXPECT_EQ(r.kind, fault_kind::hardfault);
    EXPECT_EQ(r.flags & flag::fpu_frame, 0);
    EXPECT_EQ(regs(r)[reg_m::sp], e.psp + k_basic_frame);
    EXPECT_EQ(r.status_count, 0);
    EXPECT_EQ(r.address_count, 0);
    EXPECT_EQ(regs(r).count(reg_m::basepri), 0U);
}

TEST_F(CortexM, InvalidSpIsNeverDereferenced)
{
    e.psp = 0xCCCCCCC0U; // outside the allowlist; ram is untouched
    fault_report r;
    decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
    EXPECT_EQ(r.flags & flag::frame_valid, 0);
    EXPECT_NE(r.flags & flag::registers_partial, 0);
    EXPECT_FALSE(r.sp_valid);
    EXPECT_EQ(r.snapshot_start, 0U);
    auto m = regs(r);
    EXPECT_EQ(m.count(reg_m::pc), 0U);
    EXPECT_EQ(m[reg_m::psp], 0xCCCCCCC0U);
    EXPECT_EQ(m[reg_m::r4], 0x40U);
}

TEST_F(CortexM, FrameStraddlingRegionEndIsInvalid)
{
    e.psp = k_base + sizeof ram - 0x10;
    fault_report r;
    decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
    EXPECT_EQ(r.flags & flag::frame_valid, 0);
    EXPECT_EQ(r.snapshot_start, e.psp); // the readable part is still snapshotted
}

TEST_F(CortexM, InvalidExcReturnRejectsFrame)
{
    frame(e.psp);
    e.exc_return = 0x08000123U;
    fault_report r;
    decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
    EXPECT_EQ(r.flags & flag::frame_valid, 0);
}

TEST_F(CortexM, StackingErrorsDistrustFrame)
{
    for (std::uint32_t bit : {cfsr::mstkerr, cfsr::stkerr})
    {
        frame(e.psp);
        cortex_m_fault_regs fr;
        fr.cfsr = bit;
        fault_report r;
        decode_cortex_m(arch_id::armv7m, e, &fr, regions, r);
        EXPECT_EQ(r.flags & flag::frame_valid, 0);
        EXPECT_NE(r.flags & flag::stack_overflow_suspected, 0);
        EXPECT_EQ(regs(r).count(reg_m::pc), 0U);
    }
    // MLSPERR only affects the FP part: the integer frame is still used.
    frame(e.psp);
    cortex_m_fault_regs fr;
    fr.cfsr = cfsr::mlsperr;
    fault_report r;
    decode_cortex_m(arch_id::armv7em, e, &fr, regions, r);
    EXPECT_NE(r.flags & flag::frame_valid, 0);
}

TEST_F(CortexM, FaultAddressOnlyWhenValidBitSet)
{
    frame(e.psp);
    cortex_m_fault_regs fr;
    fr.mmfar = 0x11111111U;
    fr.bfar = 0xCCCCCCCCU;
    fr.cfsr = cfsr::preciserr; // no BFARVALID
    fault_report a;
    decode_cortex_m(arch_id::armv7m, e, &fr, regions, a);
    EXPECT_EQ(a.address_count, 0);
    EXPECT_EQ(a.status_count, 6); // raw registers are still recorded

    fr.cfsr = cfsr::preciserr | cfsr::bfarvalid;
    fault_report b;
    decode_cortex_m(arch_id::armv7m, e, &fr, regions, b);
    ASSERT_EQ(b.address_count, 1);
    EXPECT_EQ(b.addresses[0], 0xCCCCCCCCU);
    EXPECT_EQ(b.address_sources[0], address_source::bfar);

    fr.cfsr = cfsr::daccviol | cfsr::mmarvalid;
    fault_report c;
    decode_cortex_m(arch_id::armv7m, e, &fr, regions, c);
    ASSERT_EQ(c.address_count, 1);
    EXPECT_EQ(c.addresses[0], 0x11111111U);
    EXPECT_EQ(c.address_sources[0], address_source::mmfar);
}

TEST_F(CortexM, AbfsrOnlyOnCortexM7)
{
    frame(e.psp);
    cortex_m_fault_regs fr;
    fr.abfsr = 0x8;
    fault_report a;
    decode_cortex_m(arch_id::armv7em, e, &fr, regions, a);
    EXPECT_EQ(a.status_count, 6);
    fr.has_abfsr = true;
    fault_report b;
    decode_cortex_m(arch_id::armv7em, e, &fr, regions, b);
    ASSERT_EQ(b.status_count, 7);
    EXPECT_EQ(b.status_ids[6], fsr_m::abfsr);
}

TEST_F(CortexM, KindFromActiveExceptionNotStackedXpsr)
{
    // A thread-mode fault stacks xPSR with IPSR = 0; Elysium derived the fault name from it and
    // printed "Unknown". The kind must come from the handler's own IPSR.
    frame(e.psp, 0x01000000U);
    const std::pair<std::uint32_t, fault_kind> cases[] = {
        {2, fault_kind::nmi},      {3, fault_kind::hardfault},  {4, fault_kind::memmanage},
        {5, fault_kind::busfault}, {6, fault_kind::usagefault}, {7, fault_kind::secure_fault},
        {11, fault_kind::unknown},
    };
    for (const auto& c : cases)
    {
        e.ipsr = c.first;
        fault_report r;
        decode_cortex_m(arch_id::armv7m, e, nullptr, regions, r);
        EXPECT_EQ(r.kind, c.second) << c.first;
    }
}

TEST(CortexMDecodeTables, CfsrTablesDifferOnlyInLazyFpBits)
{
    const bit_table v7m = cfsr_bits(arch_id::armv7m);
    const bit_table v7em = cfsr_bits(arch_id::armv7em);
    EXPECT_EQ(v7em.count, v7m.count + 2);
    std::uint32_t m = 0;
    std::uint32_t em = 0;
    for (std::size_t i = 0; i < v7m.count; ++i)
    {
        m |= 1U << v7m.items[i].bit;
    }
    for (std::size_t i = 0; i < v7em.count; ++i)
    {
        em |= 1U << v7em.items[i].bit;
    }
    EXPECT_EQ(em & ~m, cfsr::mlsperr | cfsr::lsperr);
    // Every architected ARMv7-M CFSR bit (DDI 0403E B3.2.15) is named.
    EXPECT_EQ(m, 0x030F9F9BU);
}
