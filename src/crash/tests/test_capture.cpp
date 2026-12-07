// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Capture engine tests with mocked fault reports (no exception entry is involved).

#include "clio/crash/capture.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace clio;
using namespace clio::crash;

namespace
{
constexpr std::uint64_t k_ram = 0x20000000U;

struct CaptureTest : ::testing::Test
{
    alignas(8) std::uint8_t retained[2048]{};
    alignas(8) std::uint8_t ram[1024]{};
    memory_region region{k_ram, sizeof ram, ram};
    emergency_store store;
    capture_config cfg;
    std::string text;
    std::vector<crash_event> events;
    std::vector<std::vector<std::uint8_t>> records;
    bool resume = false;
    int freezes = 0;

    static void put(void* ctx, char c) noexcept
    {
        static_cast<CaptureTest*>(ctx)->text.push_back(c);
    }
    static bool on_crash(void* ctx, const crash_event& ev) noexcept
    {
        auto* t = static_cast<CaptureTest*>(ctx);
        t->events.push_back(ev);
        t->records.emplace_back(ev.record.data, ev.record.data + ev.record.size);
        return t->resume;
    }
    static std::uint32_t freeze(void* ctx) noexcept
    {
        ++static_cast<CaptureTest*>(ctx)->freezes;
        return 77;
    }

    void SetUp() override
    {
        for (std::size_t i = 0; i < sizeof ram; ++i)
        {
            ram[i] = static_cast<std::uint8_t>(i);
        }
        store_config sc;
        sc.retained = {retained, sizeof retained};
        sc.cores = 2;
        ASSERT_EQ(store.attach(sc), status::ok);
        cfg.store = &store;
        cfg.regions = {&region, 1};
        cfg.output.put_char = &put;
        cfg.output.ctx = this;
        cfg.on_crash = &on_crash;
        cfg.on_crash_ctx = this;
        install(&cfg);
    }
    void TearDown() override
    {
        install(nullptr);
    }

    static fault_report report(std::uint64_t sp = k_ram + 0x200)
    {
        fault_report r;
        r.arch = arch_id::armv7m;
        r.kind = fault_kind::busfault;
        r.flags = flag::frame_valid;
        r.add_register(reg_m::pc, 0x08000ABCU);
        r.add_register(reg_m::sp, sp);
        r.add_status(fsr_m::cfsr, 0x8200U);
        r.add_address(0xCCCCCCCCU, address_source::bfar);
        r.pc = 0x08000ABCU;
        r.sp = sp;
        r.sp_valid = true;
        r.snapshot_start = sp;
        return r;
    }
};

struct snapshot_probe final : record_visitor
{
    std::uint64_t start = 0;
    std::vector<std::uint8_t> bytes;
    std::uint64_t bounds[3]{};
    int nested = 0;
    std::uint32_t fr = 0;
    std::string ctx;
    std::uint32_t ctx_id = 0;
    void on_stack_snapshot(std::uint64_t a, bytes_view b) noexcept override
    {
        start = a;
        bytes.assign(b.data, b.data + b.size);
    }
    void on_stack_bounds(std::uint64_t b, std::uint64_t l, std::uint64_t s) noexcept override
    {
        bounds[0] = b;
        bounds[1] = l;
        bounds[2] = s;
    }
    void on_nested(std::uint8_t, fault_kind, std::uint64_t) noexcept override
    {
        ++nested;
    }
    void on_flight_recorder(std::uint32_t id) noexcept override
    {
        fr = id;
    }
    void on_context(std::uint32_t id, bytes_view n) noexcept override
    {
        ctx_id = id;
        ctx.assign(reinterpret_cast<const char*>(n.data), n.size);
    }
};
} // namespace

TEST(CaptureNoConfig, ReturnsFalseWithoutInstall)
{
    install(nullptr);
    fault_report r;
    EXPECT_FALSE(handle_fault(r));
    EXPECT_FALSE(capture_active(0));
}

TEST_F(CaptureTest, PrimaryCaptureStoresPrintsAndCallsBack)
{
    fault_report r = report();
    resume = true;
    EXPECT_TRUE(handle_fault(r));
    ASSERT_EQ(events.size(), 1U);
    EXPECT_FALSE(events[0].nested);
    EXPECT_EQ(events[0].store_status, status::ok);
    EXPECT_EQ(events[0].report, &r);
    EXPECT_EQ(store.state(events[0].slot), slot_state::captured);
    bytes_view stored;
    ASSERT_EQ(store.read(events[0].slot, stored), status::ok);
    ASSERT_EQ(stored.size, records[0].size());
    EXPECT_EQ(std::memcmp(stored.data, records[0].data(), stored.size), 0);

    record_header h;
    ASSERT_EQ(validate(stored, &h), status::ok);
    EXPECT_EQ(h.kind, fault_kind::busfault);
    EXPECT_EQ(h.sequence, 1U);
    EXPECT_EQ(h.flags & flag::sp_in_bounds, flag::sp_in_bounds);
    EXPECT_EQ(h.flags & flag::frame_valid, flag::frame_valid);
    EXPECT_EQ(h.flags & flag::snapshot_truncated, 0);

    snapshot_probe p;
    ASSERT_EQ(parse(stored, p), status::ok);
    EXPECT_EQ(p.start, k_ram + 0x200);
    ASSERT_EQ(p.bytes.size(), cfg.max_snapshot);
    for (std::size_t i = 0; i < p.bytes.size(); ++i)
    {
        ASSERT_EQ(p.bytes[i], ram[0x200 + i]);
    }
    EXPECT_EQ(p.bounds[0], k_ram); // allowlist region used as stack bounds
    EXPECT_EQ(p.bounds[1], k_ram + sizeof ram);
    EXPECT_NE(text.find("=== CRASH DUMP BEGIN ==="), std::string::npos);
    EXPECT_NE(text.find("=== CRASH DUMP END ==="), std::string::npos);
    EXPECT_FALSE(capture_active(0));
}

TEST_F(CaptureTest, OptionalSourcesAreRecorded)
{
    static std::uint64_t ticks = 5000;
    cfg.clock.read = [](void*) noexcept { return ticks; };
    cfg.clock.domain.id = 3;
    cfg.boot_id = 0x1122334455667788U;
    cfg.context.context_id = [](void*) noexcept { return std::uint32_t{12}; };
    cfg.context_name = [](void*, std::uint32_t, char* dst, std::size_t cap) noexcept
    {
        const char n[] = "test-thread-with-a-name-longer-than-32-bytes";
        std::size_t i = 0;
        for (; i < cap && n[i] != '\0'; ++i)
        {
            dst[i] = n[i];
        }
        return sizeof n - 1; // reports more than it wrote; must be clamped
    };
    static const std::uint8_t build[40] = {0xAB};
    cfg.build_id = {build, sizeof build};
    cfg.freeze_flight_recorder = &freeze;
    cfg.flight_recorder_ctx = this;
    install(&cfg);
    fault_report r = report();
    r.note = "assert x > 0";
    handle_fault(r);
    ASSERT_EQ(records.size(), 1U);
    const bytes_view rec{records[0].data(), records[0].size()};
    record_header h;
    ASSERT_EQ(validate(rec, &h), status::ok);
    EXPECT_NE(h.flags & flag::timestamp_valid, 0);
    snapshot_probe p;
    ASSERT_EQ(parse(rec, p), status::ok);
    EXPECT_EQ(freezes, 1);
    EXPECT_EQ(p.fr, 77U);
    EXPECT_EQ(p.ctx_id, 12U);
    EXPECT_EQ(p.ctx, "test-thread-with-a-name-longer-t");
    EXPECT_NE(text.find("Thread: test-thread-with-a-name-longer-t (id=12)"), std::string::npos);
    EXPECT_NE(text.find("Note: assert x > 0"), std::string::npos);
    EXPECT_NE(text.find("Flight recorder: frozen id=77"), std::string::npos);
    EXPECT_NE(text.find("Time: boot=1122334455667788 ticks=5000 domain=3"), std::string::npos);
    EXPECT_NE(text.find("Build ID: AB000000"), std::string::npos);
}

TEST_F(CaptureTest, StackBoundsHookAndOverflowSuspicion)
{
    cfg.stack_bounds =
        [](void*, std::uint8_t, std::uint64_t, std::uint64_t& base, std::uint64_t& limit) noexcept
    {
        base = k_ram + 0x100;
        limit = k_ram + 0x300;
        return true;
    };
    install(&cfg);
    fault_report r = report(k_ram + 0x80); // below the task stack: overflowed
    handle_fault(r);
    record_header h;
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_NE(h.flags & flag::stack_overflow_suspected, 0);
    EXPECT_EQ(h.flags & flag::sp_in_bounds, 0);
    EXPECT_NE(text.find("Stack: base=20000100 limit=20000300 sp=20000080"), std::string::npos);
}

TEST_F(CaptureTest, SnapshotOnlyFromAllowlistAndBounded)
{
    fault_report r = report(0x30000000U); // SP outside every region
    handle_fault(r);
    snapshot_probe p;
    ASSERT_EQ(parse({records[0].data(), records[0].size()}, p), status::ok);
    EXPECT_TRUE(p.bytes.empty());
    record_header h;
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_EQ(h.flags & flag::sp_in_bounds, 0);

    // Near the region end: the snapshot stops at the region boundary without truncation flag.
    records.clear();
    fault_report r2 = report(k_ram + sizeof ram - 16);
    handle_fault(r2);
    snapshot_probe p2;
    ASSERT_EQ(parse({records[0].data(), records[0].size()}, p2), status::ok);
    EXPECT_EQ(p2.bytes.size(), 16U);
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_EQ(h.flags & flag::snapshot_truncated, 0);
}

TEST_F(CaptureTest, SnapshotTruncatedToSlotCapacity)
{
    cfg.max_snapshot = 4096;
    install(&cfg);
    fault_report r = report(k_ram);
    handle_fault(r);
    record_header h;
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_NE(h.flags & flag::snapshot_truncated, 0);
    EXPECT_LE(records[0].size(), store.slot_capacity() - k_nested_reserve);
}

TEST_F(CaptureTest, NoFreeSlotFallsBackToStackBuffer)
{
    for (int i = 0; i < 2; ++i)
    {
        fault_report r = report();
        r.core = 1;
        handle_fault(r);
    }
    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(events[0].store_status, status::ok);
    EXPECT_EQ(events[1].store_status, status::no_space);
    EXPECT_EQ(validate({records[1].data(), records[1].size()}), status::ok);
    EXPECT_LE(records[1].size(), k_fallback_record);
    record_header h;
    ASSERT_EQ(validate({records[1].data(), records[1].size()}, &h), status::ok);
    EXPECT_EQ(h.core, 1);
    EXPECT_EQ(h.sequence, 2U);
}

TEST_F(CaptureTest, CoreOutOfRangeIsRejected)
{
    fault_report r = report();
    r.core = emergency_store::k_max_cores;
    EXPECT_FALSE(handle_fault(r));
    EXPECT_TRUE(events.empty());
}

// A second fault while the first is being captured (here: inside the context-name hook, after
// registers are written) seals the partial record with a nested-fault TLV and reports it.
TEST_F(CaptureTest, NestedFaultSealsPartialRecord)
{
    static CaptureTest* self;
    self = this;
    cfg.context.context_id = [](void*) noexcept { return std::uint32_t{1}; };
    cfg.context_name = [](void*, std::uint32_t, char*, std::size_t) noexcept -> std::size_t
    {
        EXPECT_TRUE(capture_active(0));
        fault_report n;
        n.arch = arch_id::armv7m;
        n.kind = fault_kind::memmanage;
        n.pc = 0x0800DEADU;
        self->resume = true; // let the nested handler return into the primary capture
        EXPECT_TRUE(handle_fault(n));
        self->resume = false;
        return 0;
    };
    install(&cfg);
    fault_report r = report();
    EXPECT_FALSE(handle_fault(r));
    ASSERT_EQ(events.size(), 2U);
    EXPECT_TRUE(events[0].nested);
    EXPECT_FALSE(events[1].nested);

    // The nested record was sealed and published before the primary finished.
    record_header h;
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_NE(h.flags & flag::nested, 0);
    snapshot_probe p;
    ASSERT_EQ(parse({records[0].data(), records[0].size()}, p), status::ok);
    EXPECT_EQ(p.nested, 1);
    std::uint64_t pc = 0;
    EXPECT_TRUE(find_register({records[0].data(), records[0].size()}, reg_m::pc, pc));
    EXPECT_EQ(pc, 0x08000ABCU);
    EXPECT_NE(text.find("Nested fault: depth=1 kind=MemManage pc=0800DEAD"), std::string::npos);

    // The primary continued and its final record still carries the nested TLV and flag.
    bytes_view stored;
    ASSERT_EQ(store.read(events[1].slot, stored), status::ok);
    ASSERT_EQ(validate(stored, &h), status::ok);
    EXPECT_NE(h.flags & flag::nested, 0);
    snapshot_probe p2;
    ASSERT_EQ(parse(stored, p2), status::ok);
    EXPECT_EQ(p2.nested, 1);
    EXPECT_FALSE(p2.bytes.empty());
}

TEST_F(CaptureTest, ThirdLevelFaultDoesNotRecurse)
{
    static CaptureTest* self;
    static bool nested_running;
    static int third_level;
    self = this;
    nested_running = false;
    third_level = 0;
    cfg.context.context_id = [](void*) noexcept { return std::uint32_t{1}; };
    cfg.context_name = [](void*, std::uint32_t, char*, std::size_t) noexcept -> std::size_t
    {
        fault_report n;
        n.kind = fault_kind::busfault;
        self->resume = true;
        nested_running = true;
        handle_fault(n);
        nested_running = false;
        self->resume = false;
        return 0;
    };
    // The nested handler's text output faults again: depth 2 must neither record nor call back.
    cfg.output.put_char = [](void*, char) noexcept
    {
        if (nested_running && third_level == 0)
        {
            ++third_level;
            fault_report n;
            const std::size_t before = self->events.size();
            EXPECT_FALSE(handle_fault(n));
            EXPECT_EQ(self->events.size(), before);
        }
    };
    install(&cfg);
    fault_report r = report();
    handle_fault(r);
    EXPECT_EQ(third_level, 1);
    ASSERT_EQ(events.size(), 2U);
    EXPECT_TRUE(events[0].nested);
    EXPECT_FALSE(capture_active(0));
}

TEST_F(CaptureTest, NestedBeforeWriterStartsOnlyCallsBack)
{
    static CaptureTest* self;
    static int calls;
    self = this;
    calls = 0;
    cfg.freeze_flight_recorder = [](void*) noexcept -> std::uint32_t
    {
        if (calls++ == 0)
        {
            fault_report n;
            self->resume = true;
            handle_fault(n);
            self->resume = false;
        }
        return 0;
    };
    install(&cfg);
    fault_report r = report();
    handle_fault(r);
    ASSERT_EQ(events.size(), 2U);
    EXPECT_TRUE(events[0].nested);
    EXPECT_EQ(events[0].record.size, 0U);
    EXPECT_EQ(validate({records[1].data(), records[1].size()}), status::ok);
}

TEST_F(CaptureTest, ResumeVerdictComesFromCallback)
{
    fault_report r = report();
    resume = false;
    EXPECT_FALSE(handle_fault(r));
    cfg.on_crash = nullptr;
    install(&cfg);
    EXPECT_FALSE(handle_fault(r));
}

TEST_F(CaptureTest, EmptyFullDescendingStackAtTopOfRamIsInBounds)
{
    // Empty full-descending stack has SP == reg.base + reg.size (one past last byte of RAM).
    const std::uint64_t top = k_ram + sizeof ram;
    fault_report r = report(top);
    handle_fault(r);
    ASSERT_EQ(records.size(), 1U);
    record_header h;
    ASSERT_EQ(validate({records[0].data(), records[0].size()}, &h), status::ok);
    EXPECT_NE(h.flags & flag::sp_in_bounds, 0);
    EXPECT_EQ(h.flags & flag::stack_overflow_suspected, 0);
    EXPECT_NE(text.find("Stack: base=20000000 limit=20000400 sp=20000400"), std::string::npos);
}
