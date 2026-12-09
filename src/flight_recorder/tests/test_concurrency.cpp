// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "fr_test_util.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>

using namespace fr_test;
using clio::bytes_view;
using clio::status;

namespace
{

constexpr int k_threads = 4;

// Self-describing payload: thread id, counter, then bytes derived from both.
std::vector<std::uint8_t> make_payload(std::uint32_t tid, std::uint32_t n)
{
    const std::size_t len = 8U + ((tid * 7U + n * 13U) % 57U);
    std::vector<std::uint8_t> v(len);
    for (unsigned i = 0; i < 4; ++i)
    {
        v[i] = static_cast<std::uint8_t>(tid >> (8U * i));
        v[4 + i] = static_cast<std::uint8_t>(n >> (8U * i));
    }
    for (std::size_t i = 8; i < len; ++i)
    {
        v[i] = static_cast<std::uint8_t>((tid * 31U) ^ (n * 17U) ^ i);
    }
    return v;
}

std::mutex g_cs_mutex;
std::uint32_t mutex_enter(void*) noexcept
{
    g_cs_mutex.lock();
    return 0;
}
void mutex_exit(void*, std::uint32_t) noexcept
{
    g_cs_mutex.unlock();
}

struct producer_log
{
    std::vector<std::uint32_t> ok;
    std::uint32_t disabled = 0;
    std::uint32_t other = 0;
};

void freeze_during_producers(bool use_cs, std::uint32_t freeze_after)
{
    constexpr std::uint32_t per_thread = 4000;
    region_buffer region(fr::region_size(k_threads * per_thread * 84U));
    fr::recorder rec;
    clio::critical_section cs{mutex_enter, mutex_exit, nullptr};
    fr::config cfg{};
    cfg.cs = use_cs ? &cs : nullptr;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);

    std::atomic<std::uint32_t> total_ok{0};
    std::atomic<bool> go{false};
    std::vector<producer_log> logs(k_threads);
    std::vector<std::thread> threads;
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                while (!go.load())
                {
                }
                for (std::uint32_t n = 0; n < per_thread; ++n)
                {
                    const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                    const status st = rec.append(bytes_view{p.data(), p.size()});
                    if (st == status::ok)
                    {
                        logs[t].ok.push_back(n);
                        total_ok.fetch_add(1);
                    }
                    else if (st == status::disabled)
                    {
                        ++logs[t].disabled;
                    }
                    else
                    {
                        ++logs[t].other;
                    }
                }
            });
    }
    go.store(true);
    while (total_ok.load() < freeze_after)
    {
        std::this_thread::yield();
    }
    const std::uint32_t ok_at_freeze = total_ok.load();
    ASSERT_TRUE(rec.freeze());
    for (auto& th : threads)
    {
        th.join();
    }

    std::set<std::pair<std::uint32_t, std::uint32_t>> expected;
    std::uint32_t disabled = 0;
    for (int t = 0; t < k_threads; ++t)
    {
        EXPECT_EQ(logs[t].other, 0U);
        disabled += logs[t].disabled;
        for (auto n : logs[t].ok)
        {
            expected.insert({static_cast<std::uint32_t>(t), n});
        }
    }
    const auto d = decode(region.view());
    ASSERT_EQ(d.st, status::ok);
    EXPECT_EQ(d.summary.corrupt, 0U);
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    std::set<std::uint32_t> seqs;
    for (const auto& r : d.records)
    {
        ASSERT_GE(r.payload.size(), 8U);
        const std::uint32_t tid = rd32(r.payload.data());
        const std::uint32_t n = rd32(r.payload.data() + 4);
        EXPECT_EQ(r.payload, make_payload(tid, n));
        EXPECT_TRUE(got.insert({tid, n}).second);
        EXPECT_TRUE(seqs.insert(r.sequence).second);
    }
    // Exactly the records whose append returned ok are in the frozen image.
    EXPECT_EQ(got, expected);
    EXPECT_GE(expected.size(), ok_at_freeze);
    const auto s = rec.get_stats();
    EXPECT_EQ(s.committed, expected.size());
    EXPECT_EQ(s.dropped + s.failed_commits, disabled);
    EXPECT_EQ(s.in_flight, 0U);
    // Every record with a sequence below the freeze point that was not committed failed.
    EXPECT_LE(expected.size(), s.freeze_sequence);
}

} // namespace

TEST(flight_recorder_concurrency, freeze_during_concurrent_producers_lock_free)
{
    for (std::uint32_t at : {50U, 2000U, 9000U})
    {
        SCOPED_TRACE(at);
        freeze_during_producers(false, at);
    }
}

TEST(flight_recorder_concurrency, freeze_during_concurrent_producers_critical_section)
{
    for (std::uint32_t at : {100U, 5000U})
    {
        SCOPED_TRACE(at);
        freeze_during_producers(true, at);
    }
}

// Overwrite with a tiny region and heavy contention: producers wrap repeatedly while other
// producers are active. Wrapping waits for in_flight == 0 (returning status::busy when another
// reservation is still open), so no bytes are ever overwritten concurrently and nothing decoded
// may be corrupt, torn, or duplicated.
TEST(flight_recorder_concurrency, overwrite_contention_never_yields_torn_records)
{
    for (int round = 0; round < 5; ++round)
    {
        region_buffer region(fr::region_size(1024));
        fr::recorder rec;
        ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
        std::atomic<bool> go{false};
        std::vector<std::vector<std::uint32_t>> ok(k_threads);
        std::vector<std::thread> threads;
        for (int t = 0; t < k_threads; ++t)
        {
            threads.emplace_back(
                [&, t]
                {
                    while (!go.load())
                    {
                    }
                    for (std::uint32_t n = 0; n < 20000; ++n)
                    {
                        const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                        if (rec.append(bytes_view{p.data(), p.size()}) == status::ok)
                        {
                            ok[t].push_back(n);
                        }
                    }
                });
        }
        go.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(2 + round));
        (void)rec.freeze();
        for (auto& th : threads)
        {
            th.join();
        }
        const auto d = decode(region.view());
        ASSERT_EQ(d.st, status::ok);
        std::set<std::pair<std::uint32_t, std::uint32_t>> got;
        for (const auto& r : d.records)
        {
            const std::uint32_t tid = rd32(r.payload.data());
            const std::uint32_t n = rd32(r.payload.data() + 4);
            ASSERT_LT(tid, static_cast<std::uint32_t>(k_threads));
            EXPECT_EQ(r.payload, make_payload(tid, n));
            EXPECT_TRUE(got.insert({tid, n}).second);
            EXPECT_TRUE(std::binary_search(ok[tid].begin(), ok[tid].end(), n));
        }
        const auto s = rec.get_stats();
        EXPECT_LE(d.records.size(), s.committed);
        EXPECT_EQ(s.in_flight, 0U);
    }
}

TEST(flight_recorder_concurrency, overwrite_contention_critical_section_race_free)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    clio::critical_section cs{mutex_enter, mutex_exit, nullptr};
    fr::config cfg{};
    cfg.overflow = fr::policy::overwrite_oldest;
    cfg.cs = &cs;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);

    std::atomic<bool> go{false};
    std::atomic<std::uint32_t> total_ok{0};
    std::vector<std::vector<std::uint32_t>> ok(k_threads);
    std::vector<std::thread> threads;
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                while (!go.load())
                {
                }
                for (std::uint32_t n = 0; n < 4000; ++n)
                {
                    const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                    const status st = rec.append(bytes_view{p.data(), p.size()});
                    if (st == status::ok)
                    {
                        ok[t].push_back(n);
                        total_ok.fetch_add(1, std::memory_order_relaxed);
                    }
                    else
                    {
                        EXPECT_TRUE(st == status::busy || st == status::disabled);
                    }
                }
            });
    }
    go.store(true);
    while (total_ok.load(std::memory_order_relaxed) < 400U)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(rec.freeze());
    for (auto& th : threads)
    {
        th.join();
    }

    std::vector<std::uint8_t> snap(fr::region_size(512));
    std::size_t written = 0;
    ASSERT_EQ(rec.snapshot(clio::mutable_bytes{snap.data(), snap.size()}, written), status::ok);
    ASSERT_EQ(written, snap.size());

    const auto d = decode(bytes_view{snap.data(), written});
    ASSERT_EQ(d.st, status::ok);
    EXPECT_FALSE(d.records.empty());
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    for (const auto& r : d.records)
    {
        const std::uint32_t tid = rd32(r.payload.data());
        const std::uint32_t n = rd32(r.payload.data() + 4);
        ASSERT_LT(tid, static_cast<std::uint32_t>(k_threads));
        EXPECT_EQ(r.payload, make_payload(tid, n));
        EXPECT_TRUE(got.insert({tid, n}).second);
        EXPECT_TRUE(std::binary_search(ok[tid].begin(), ok[tid].end(), n));
    }
    const auto s = rec.get_stats();
    EXPECT_EQ(s.in_flight, 0U);
    EXPECT_LE(d.records.size(), s.committed);
}

TEST(flight_recorder_concurrency, overwrite_mixed_split_reservations_and_appends_race_free)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);

    std::atomic<bool> go{false};
    std::atomic<std::uint32_t> total_ok{0};
    std::atomic<int> finished{0};
    std::vector<std::vector<std::uint32_t>> ok(k_threads);
    std::vector<std::thread> threads;
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                while (!go.load())
                {
                }
                for (std::uint32_t n = 0; n < 3000; ++n)
                {
                    const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                    if ((n % 3U) == 0U)
                    {
                        fr::reservation r{};
                        const status st = rec.reserve(p.size(), r);
                        if (st != status::ok)
                        {
                            EXPECT_TRUE(st == status::busy || st == status::disabled);
                            continue;
                        }
                        const std::size_t half = p.size() / 2U;
                        ASSERT_EQ(rec.write(r, p.data(), half), status::ok);
                        if ((n % 9U) == 0U)
                        {
                            std::this_thread::yield();
                        }
                        if ((n % 12U) == 0U)
                        {
                            rec.abort(r);
                            continue;
                        }
                        ASSERT_EQ(rec.write(r, p.data() + half, p.size() - half), status::ok);
                        const status cst = rec.commit(r);
                        if (cst == status::ok)
                        {
                            ok[t].push_back(n);
                            total_ok.fetch_add(1, std::memory_order_relaxed);
                        }
                        else
                        {
                            EXPECT_EQ(cst, status::disabled);
                        }
                    }
                    else
                    {
                        const status st = rec.append(bytes_view{p.data(), p.size()});
                        if (st == status::ok)
                        {
                            ok[t].push_back(n);
                            total_ok.fetch_add(1, std::memory_order_relaxed);
                        }
                        else
                        {
                            EXPECT_TRUE(st == status::busy || st == status::disabled);
                        }
                    }
                }
                finished.fetch_add(1, std::memory_order_release);
            });
    }
    go.store(true);
    while (total_ok.load(std::memory_order_relaxed) < 300U &&
           finished.load(std::memory_order_acquire) < k_threads)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(rec.freeze());
    for (auto& th : threads)
    {
        th.join();
    }

    const auto d = decode(region.view());
    ASSERT_EQ(d.st, status::ok);
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    for (const auto& r : d.records)
    {
        const std::uint32_t tid = rd32(r.payload.data());
        const std::uint32_t n = rd32(r.payload.data() + 4);
        ASSERT_LT(tid, static_cast<std::uint32_t>(k_threads));
        EXPECT_EQ(r.payload, make_payload(tid, n));
        EXPECT_TRUE(got.insert({tid, n}).second);
        EXPECT_TRUE(std::binary_search(ok[tid].begin(), ok[tid].end(), n));
    }
    EXPECT_EQ(rec.get_stats().in_flight, 0U);
}

TEST(flight_recorder_concurrency, drop_newest_concurrent_producers_and_snapshot_race_free)
{
    region_buffer region(fr::region_size(2048));
    fr::recorder rec;
    fr::config cfg{};
    cfg.overflow = fr::policy::drop_newest;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);

    std::atomic<bool> go{false};
    std::vector<std::vector<std::uint32_t>> ok(k_threads);
    std::atomic<std::uint32_t> rejected{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                while (!go.load())
                {
                }
                for (std::uint32_t n = 0; n < 2000; ++n)
                {
                    const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                    const status st = rec.append(bytes_view{p.data(), p.size()});
                    if (st == status::ok)
                    {
                        ok[t].push_back(n);
                    }
                    else
                    {
                        EXPECT_TRUE(st == status::no_space || st == status::disabled ||
                                    st == status::busy);
                        rejected.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
    }
    go.store(true);
    while (rejected.load(std::memory_order_relaxed) < 200U)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(rec.freeze());
    for (auto& th : threads)
    {
        th.join();
    }

    std::vector<std::uint8_t> snap(fr::region_size(2048));
    std::size_t written = 0;
    ASSERT_EQ(rec.snapshot(clio::mutable_bytes{snap.data(), snap.size()}, written), status::ok);
    ASSERT_EQ(written, snap.size());

    std::set<std::pair<std::uint32_t, std::uint32_t>> expected;
    for (int t = 0; t < k_threads; ++t)
    {
        for (auto n : ok[t])
        {
            expected.insert({static_cast<std::uint32_t>(t), n});
        }
    }

    const auto d = decode(bytes_view{snap.data(), written});
    ASSERT_EQ(d.st, status::ok);
    EXPECT_EQ(d.summary.corrupt, 0U);
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    for (const auto& r : d.records)
    {
        const std::uint32_t tid = rd32(r.payload.data());
        const std::uint32_t n = rd32(r.payload.data() + 4);
        EXPECT_EQ(r.payload, make_payload(tid, n));
        EXPECT_TRUE(got.insert({tid, n}).second);
    }
    EXPECT_EQ(got, expected);
    const auto s = rec.get_stats();
    EXPECT_EQ(s.committed, expected.size());
    EXPECT_EQ(s.dropped + s.failed_commits, rejected.load());
    EXPECT_EQ(s.in_flight, 0U);
}

TEST(flight_recorder_concurrency, freeze_from_fault_and_concurrent_snapshot_race_free)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);

    std::atomic<bool> go{false};
    std::atomic<std::uint32_t> total_ok{0};
    std::vector<std::vector<std::uint32_t>> ok(k_threads);
    std::vector<std::thread> producers;
    for (int t = 0; t < k_threads; ++t)
    {
        producers.emplace_back(
            [&, t]
            {
                while (!go.load())
                {
                }
                for (std::uint32_t n = 0; n < 5000; ++n)
                {
                    const auto p = make_payload(static_cast<std::uint32_t>(t), n);
                    const status st = rec.append(bytes_view{p.data(), p.size()});
                    if (st == status::ok)
                    {
                        ok[t].push_back(n);
                        total_ok.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
    }

    // Snapshot thread polls concurrently while producers are still running and unwinding after
    // freeze_from_fault(): verifies snapshot() never races with late post-freeze counter updates.
    std::vector<std::uint8_t> snap(fr::region_size(512));
    std::size_t snap_written = 0;
    std::thread snapshotter(
        [&]
        {
            while (!go.load())
            {
            }
            while (rec.snapshot(clio::mutable_bytes{snap.data(), snap.size()}, snap_written) !=
                   status::ok)
            {
                std::this_thread::yield();
            }
        });

    go.store(true);
    while (total_ok.load(std::memory_order_relaxed) < 250U)
    {
        std::this_thread::yield();
    }
    rec.freeze_from_fault(0xFA17U);
    rec.freeze_from_fault(0xFA18U); // repeated fault call while snapshotter polls

    snapshotter.join();
    for (auto& th : producers)
    {
        th.join();
    }

    ASSERT_EQ(snap_written, snap.size());
    const auto d = decode(bytes_view{snap.data(), snap_written});
    ASSERT_EQ(d.st, status::ok);
    EXPECT_FALSE(d.records.empty());
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    for (const auto& r : d.records)
    {
        const std::uint32_t tid = rd32(r.payload.data());
        const std::uint32_t n = rd32(r.payload.data() + 4);
        ASSERT_LT(tid, static_cast<std::uint32_t>(k_threads));
        EXPECT_EQ(r.payload, make_payload(tid, n));
        EXPECT_TRUE(got.insert({tid, n}).second);
        EXPECT_TRUE(std::binary_search(ok[tid].begin(), ok[tid].end(), n));
    }
    const auto s = rec.get_stats();
    EXPECT_TRUE(s.frozen);
    EXPECT_EQ(s.freeze_cause, fr::trigger_reason::fault);
    EXPECT_EQ(s.trigger_code, 0xFA17U);
    EXPECT_EQ(s.in_flight, 0U);
}
