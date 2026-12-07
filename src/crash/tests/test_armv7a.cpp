// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// decode_armv7a() with synthetic entry blocks (mocked; no CP15 or exception entry).

#include "clio/crash/armv7a.hpp"
#include "clio/crash/decode.hpp"

#include <gtest/gtest.h>

#include <map>

using namespace clio;
using namespace clio::crash;

namespace
{
constexpr std::uint32_t k_svc_arm = 0x600001D3U;   // SVC mode, ARM state, I/F masked
constexpr std::uint32_t k_usr_thumb = 0x60000030U; // USR mode, Thumb state

armv7a_entry entry(fault_kind k, std::uint32_t lr, std::uint32_t spsr)
{
    armv7a_entry e{};
    for (std::uint32_t i = 0; i < 13; ++i)
    {
        e.r[i] = 0x100 + i;
    }
    e.lr_exc = lr;
    e.spsr = spsr;
    e.sp_mode = 0x60100000U;
    e.lr_mode = 0x60001235U;
    e.spsr_mode = 0x600001D3U;
    e.kind = static_cast<std::uint8_t>(k);
    e.banked_valid = 1;
    return e;
}

std::map<int, std::uint64_t> regs(const fault_report& r)
{
    std::map<int, std::uint64_t> m;
    for (std::size_t i = 0; i < r.reg_count; ++i)
    {
        m[r.reg_ids[i]] = r.reg_values[i];
    }
    return m;
}
} // namespace

TEST(Armv7a, PcAdjustmentPerExceptionAndState)
{
    struct tcase
    {
        fault_kind kind;
        std::uint32_t spsr;
        std::uint32_t expected_pc;
    };
    const std::uint32_t lr = 0x60001008U;
    const tcase cases[] = {
        {fault_kind::data_abort, k_svc_arm, lr - 8},
        {fault_kind::data_abort, k_usr_thumb, lr - 8},
        {fault_kind::prefetch_abort, k_svc_arm, lr - 4},
        {fault_kind::prefetch_abort, k_usr_thumb, lr - 4},
        {fault_kind::undefined_instruction, k_svc_arm, lr - 4},
        // Elysium always subtracted 4; in Thumb state LR_und is the instruction + 2.
        {fault_kind::undefined_instruction, k_usr_thumb, lr - 2},
    };
    for (const tcase& c : cases)
    {
        armv7a_entry e = entry(c.kind, lr, c.spsr);
        fault_report r;
        decode_armv7a(e, {}, r);
        EXPECT_EQ(r.pc, c.expected_pc);
        EXPECT_EQ(regs(r)[reg_a::pc], c.expected_pc);
        EXPECT_EQ(e.resume_pc, c.expected_pc);
        EXPECT_EQ(r.kind, c.kind);
        EXPECT_EQ(r.arch, arch_id::armv7a);
    }
}

TEST(Armv7a, BankedRegistersOfInterruptedMode)
{
    armv7a_entry e = entry(fault_kind::data_abort, 0x60001008U, k_svc_arm);
    fault_report r;
    decode_armv7a(e, {}, r);
    auto m = regs(r);
    EXPECT_EQ(m[reg_a::sp], 0x60100000U);
    EXPECT_EQ(m[reg_a::lr], 0x60001235U);
    EXPECT_EQ(m[reg_a::cpsr], k_svc_arm);
    EXPECT_EQ(m[reg_a::spsr], 0x600001D3U);
    EXPECT_EQ(m[12], 0x10CU);
    EXPECT_TRUE(r.sp_valid);
    EXPECT_EQ(r.snapshot_start, 0x60100000U);

    // USR/SYS have no SPSR.
    armv7a_entry u = entry(fault_kind::data_abort, 0x60001008U, k_usr_thumb);
    fault_report ru;
    decode_armv7a(u, {}, ru);
    EXPECT_EQ(regs(ru).count(reg_a::spsr), 0U);

    // Unreadable mode (banked_valid == 0): partial registers, no SP.
    armv7a_entry x = entry(fault_kind::data_abort, 0x60001008U, 0x600001DAU);
    x.sp_mode = 0;
    x.banked_valid = 0;
    fault_report rx;
    decode_armv7a(x, {}, rx);
    EXPECT_NE(rx.flags & flag::registers_partial, 0);
    EXPECT_FALSE(rx.sp_valid);
    EXPECT_EQ(regs(rx).count(reg_a::sp), 0U);

    // Valid banked read with legitimate NULL SP (sp_mode == 0, banked_valid == 1):
    // must NOT be treated as partial and must record SP=0 and LR.
    armv7a_entry z = entry(fault_kind::data_abort, 0x60001008U, k_svc_arm);
    z.sp_mode = 0;
    z.banked_valid = 1;
    fault_report rz;
    decode_armv7a(z, {}, rz);
    EXPECT_EQ(rz.flags & flag::registers_partial, 0);
    EXPECT_TRUE(rz.sp_valid);
    EXPECT_EQ(rz.sp, 0U);
    auto mz = regs(rz);
    ASSERT_EQ(mz.count(reg_a::sp), 1U);
    EXPECT_EQ(mz[reg_a::sp], 0U);
    EXPECT_EQ(mz[reg_a::lr], 0x60001235U);
}

TEST(Armv7a, FarRecordedOnlyWhenValidForStatus)
{
    armv7a_fault_regs fr;
    fr.dfar = 0xCCCCCCCCU;
    fr.ifar = 0x12345678U;

    fr.dfsr = 0x801; // alignment fault, write
    armv7a_entry e = entry(fault_kind::data_abort, 0x60001008U, k_svc_arm);
    fault_report a;
    decode_armv7a(e, fr, a);
    ASSERT_EQ(a.address_count, 1);
    EXPECT_EQ(a.addresses[0], 0xCCCCCCCCU);
    EXPECT_EQ(a.address_sources[0], address_source::dfar);
    EXPECT_EQ(a.status_count, 4);

    fr.dfsr = 0x406; // FS = 0b10110: asynchronous external abort, DFAR UNKNOWN
    fault_report b;
    decode_armv7a(e, fr, b);
    EXPECT_EQ(b.address_count, 0);

    fr.ifsr = 0x005; // translation fault (section)
    armv7a_entry p = entry(fault_kind::prefetch_abort, 0x60001004U, k_svc_arm);
    fault_report c;
    decode_armv7a(p, fr, c);
    ASSERT_EQ(c.address_count, 1);
    EXPECT_EQ(c.addresses[0], 0x12345678U);

    armv7a_entry u = entry(fault_kind::undefined_instruction, 0x60001004U, k_svc_arm);
    fault_report d;
    decode_armv7a(u, fr, d);
    EXPECT_EQ(d.address_count, 0);
}

TEST(Armv7a, FaultStatusTable)
{
    EXPECT_EQ(armv7a_fault_status(0x406), 0x16);
    EXPECT_EQ(armv7a_fault_status(0x80D), 0x0D);
    EXPECT_STREQ(armv7a_fault_status_text(0x01, true), "Alignment fault");
    EXPECT_STREQ(armv7a_fault_status_text(0x05, false), "Translation fault (section)");
    EXPECT_EQ(armv7a_fault_status_text(0x04, false), nullptr); // DFSR-only encoding
    EXPECT_EQ(armv7a_fault_status_text(0x16, false), nullptr);
    EXPECT_EQ(armv7a_fault_status_text(0x00, true), nullptr);
    EXPECT_TRUE(armv7a_far_valid(0x0F, true));
    EXPECT_FALSE(armv7a_far_valid(0x02, true));
    EXPECT_FALSE(armv7a_far_valid(0x18, true));
    EXPECT_FALSE(armv7a_far_valid(0x1F, true));
}
