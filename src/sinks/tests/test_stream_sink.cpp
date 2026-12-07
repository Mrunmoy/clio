// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log/logger.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/stream_sink.hpp"

#include <gtest/gtest.h>

#include <random>
#include <vector>

using namespace clio;
using namespace clio::sinks;

namespace
{
// Scriptable fake transport.
struct fake_link
{
    std::vector<std::uint8_t> wire;
    std::size_t budget = 1u << 30; // bytes accepted until refilled
    std::size_t max_per_call = 1u << 30;
    bool is_ready = true;
    unsigned write_calls = 0;
    unsigned ready_calls = 0;
    std::vector<std::size_t> datagrams;
    // Models a FIFO that drains by itself: a short write caused by the per-call limit is followed
    // by a writable notification issued from inside write().
    stream_sink* notify_target = nullptr;

    static std::size_t write(void* c, const std::uint8_t* d, std::size_t n) noexcept
    {
        auto* self = static_cast<fake_link*>(c);
        ++self->write_calls;
        std::size_t k = n < self->budget ? n : self->budget;
        k = k < self->max_per_call ? k : self->max_per_call;
        self->wire.insert(self->wire.end(), d, d + k);
        self->budget -= k;
        if (k != 0)
        {
            self->datagrams.push_back(k);
        }
        if (k < n && self->budget != 0 && self->notify_target != nullptr)
        {
            self->notify_target->notify_writable();
        }
        return k;
    }
    static bool ready(void* c) noexcept
    {
        auto* self = static_cast<fake_link*>(c);
        ++self->ready_calls;
        return self->is_ready;
    }
    transport t(bool with_ready = false)
    {
        return {&write, with_ready ? &ready : nullptr, this};
    }
};

// Receiver model written from docs/EVENT_FORMAT.md "Framing": split at 0x00, decode, verify CRC.
std::vector<std::vector<std::uint8_t>> receive(const std::vector<std::uint8_t>& bytes,
                                               unsigned* bad = nullptr)
{
    std::vector<std::vector<std::uint8_t>> out;
    std::vector<std::uint8_t> cur;
    for (std::uint8_t b : bytes)
    {
        if (b != 0)
        {
            cur.push_back(b);
            continue;
        }
        if (!cur.empty())
        {
            std::uint8_t rec[1024];
            status st = status::ok;
            const std::size_t n =
                wire::unframe_record({cur.data(), cur.size()}, rec, sizeof rec, st);
            if (n != 0 && st == status::ok)
            {
                out.emplace_back(rec, rec + n);
            }
            else if (bad != nullptr)
            {
                ++*bad;
            }
        }
        cur.clear();
    }
    return out;
}

struct StreamTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[8192]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    detail::site site{0xCAFE, 3, 2, wire::kind::log};
    std::vector<std::vector<std::uint8_t>> sent;

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
    }
    // Emits one record and feeds it straight to the sink.
    status feed(sink& s, unsigned value, const char* text = "payload")
    {
        EXPECT_EQ(lg.emit(site, value, text), status::ok);
        auto v = ring.peek();
        wire::parsed_record p{};
        EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
        sent.emplace_back(v.data, v.data + v.size);
        const status st = s.offer(p, {v.data, v.size});
        ring.pop();
        return st;
    }
};
} // namespace

TEST_F(StreamTest, RandomPartialWritesDeliverEveryFrameIntact)
{
    std::mt19937 rng(77);
    fake_link link;
    std::uint8_t staging[4096];
    stream_sink s;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging), status::ok);
    link.notify_target = &s;
    for (unsigned i = 0; i < 500; ++i)
    {
        link.max_per_call = 1 + rng() % 13;
        if (rng() % 2 == 0)
        {
            link.budget = rng() % 400;
            s.notify_writable();
        }
        ASSERT_EQ(feed(s, i, i % 2 ? "x" : "a somewhat longer string argument"), status::ok)
            << i << " staged=" << s.staged_bytes() << " state=" << int(s.state())
            << " budget=" << link.budget;
    }
    link.budget = 1u << 30;
    link.max_per_call = 7;
    for (int i = 0; i < 1000 && s.flush() != status::ok; ++i)
    {
        s.notify_writable();
    }
    ASSERT_EQ(s.flush(), status::ok);
    unsigned bad = 0;
    auto got = receive(link.wire, &bad);
    EXPECT_EQ(bad, 0U);
    EXPECT_EQ(got, sent);
    EXPECT_GT(s.stream_statistics().short_writes, 0U);
    EXPECT_EQ(s.stats().dropped, 0U);
}

TEST_F(StreamTest, BackpressureStopsWritesUntilNotified)
{
    fake_link link;
    link.budget = 0;
    std::uint8_t staging[1024];
    stream_sink s;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging), status::ok);
    ASSERT_EQ(feed(s, 1), status::ok);
    EXPECT_EQ(link.write_calls, 1U);
    EXPECT_EQ(s.state(), link_state::waiting);
    for (unsigned i = 2; i < 6; ++i)
    {
        ASSERT_EQ(feed(s, i), status::ok);
        (void)s.poll();
    }
    EXPECT_EQ(link.write_calls, 1U); // never polled while unavailable
    EXPECT_EQ(s.flush(), status::would_block);
    link.budget = 1u << 30;
    s.notify_writable();
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(receive(link.wire), sent);
}

TEST_F(StreamTest, FullStagingDropsNewestAndCounts)
{
    fake_link link;
    link.budget = 0;
    std::uint8_t staging[200];
    stream_sink s;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging), status::ok);
    unsigned ok = 0;
    unsigned dropped = 0;
    for (unsigned i = 0; i < 20; ++i)
    {
        const status st = feed(s, i);
        (st == status::ok ? ok : dropped) += 1;
    }
    EXPECT_GT(dropped, 0U);
    EXPECT_EQ(s.stats().dropped, dropped);
    EXPECT_EQ(s.stats().accepted, ok);
    link.budget = 1u << 30;
    s.notify_writable();
    EXPECT_EQ(s.flush(), status::ok);
    auto got = receive(link.wire);
    ASSERT_EQ(got.size(), ok);
    for (unsigned i = 0; i < ok; ++i)
    {
        EXPECT_EQ(got[i], sent[i]); // the oldest were kept
    }
}

TEST_F(StreamTest, DisconnectMidFrameThenReconnectResynchronises)
{
    fake_link link;
    std::uint8_t staging[2048];
    stream_sink s;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging), status::ok);
    ASSERT_EQ(feed(s, 0), status::ok); // fully written
    link.budget = 5;                   // next frame cut after 5 bytes
    ASSERT_EQ(feed(s, 1), status::ok);
    s.notify_disconnected();
    const unsigned calls = link.write_calls;
    for (unsigned i = 2; i < 6; ++i)
    {
        ASSERT_EQ(feed(s, i), status::ok);
        s.notify_writable(); // stale readiness while disconnected must be ignored
        (void)s.poll();
    }
    EXPECT_EQ(s.state(), link_state::disconnected);
    EXPECT_EQ(link.write_calls, calls);
    link.budget = 1u << 30;
    s.notify_connected();
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(s.stream_statistics().discarded_partial, 1U);
    EXPECT_EQ(s.stream_statistics().reconnects, 1U);
    EXPECT_EQ(s.stats().dropped, 1U);
    unsigned bad = 0;
    auto got = receive(link.wire, &bad);
    EXPECT_EQ(bad, 1U); // the cut frame plus the resync delimiter: rejected by CRC/COBS
    ASSERT_EQ(got.size(), 5U);
    EXPECT_EQ(got[0], sent[0]);
    for (unsigned i = 1; i < 5; ++i)
    {
        EXPECT_EQ(got[i], sent[i + 1]);
    }
}

TEST_F(StreamTest, StartDisconnectedStagesUntilConnected)
{
    fake_link link;
    std::uint8_t staging[1024];
    stream_sink s;
    stream_sink_config cfg;
    cfg.start_connected = false;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging, cfg), status::ok);
    ASSERT_EQ(feed(s, 1), status::ok);
    EXPECT_EQ(link.write_calls, 0U);
    s.notify_connected();
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(receive(link.wire), sent);
}

TEST_F(StreamTest, ReadyFalseWaitsAndPolledReadinessWhenTransportCannotNotify)
{
    fake_link link;
    link.is_ready = false;
    std::uint8_t staging[1024];
    stream_sink notifying;
    ASSERT_EQ(notifying.init(link.t(true), staging, sizeof staging), status::ok);
    ASSERT_EQ(feed(notifying, 1), status::ok);
    EXPECT_EQ(link.write_calls, 0U);
    const unsigned ready_calls = link.ready_calls;
    (void)notifying.poll();
    (void)notifying.poll();
    EXPECT_EQ(link.ready_calls, ready_calls); // waiting for notify_writable
    link.is_ready = true;
    notifying.notify_writable();
    EXPECT_EQ(notifying.flush(), status::ok);

    fake_link link2;
    link2.is_ready = false;
    std::uint8_t staging2[1024];
    stream_sink polled;
    stream_sink_config cfg;
    cfg.transport_notifies = false;
    ASSERT_EQ(polled.init(link2.t(true), staging2, sizeof staging2, cfg), status::ok);
    ASSERT_EQ(feed(polled, 2), status::ok);
    (void)polled.poll();
    EXPECT_GT(link2.ready_calls, 1U);
    link2.is_ready = true;
    EXPECT_EQ(polled.flush(), status::ok);
    EXPECT_EQ(receive(link2.wire).size(), 1U);
}

TEST_F(StreamTest, DatagramModeWritesWholeFramesEvenAcrossWrap)
{
    fake_link link;
    std::uint8_t staging[150];
    stream_sink s;
    stream_sink_config cfg;
    cfg.datagram = true;
    ASSERT_EQ(s.init(link.t(), staging, sizeof staging, cfg), status::ok);
    for (unsigned i = 0; i < 40; ++i)
    {
        link.budget = (i % 3 == 0) ? 0 : (1u << 30);
        (void)feed(s, i);
        s.notify_writable();
        (void)s.poll();
    }
    link.budget = 1u << 30;
    s.notify_writable();
    EXPECT_EQ(s.flush(), status::ok);
    auto got = receive(link.wire);
    EXPECT_EQ(got.size(), link.datagrams.size());
    for (std::size_t n : link.datagrams)
    {
        EXPECT_GT(n, 16U); // a whole frame, never a fragment
    }
    EXPECT_EQ(got.size() + s.stats().dropped, 40U);
}

TEST_F(StreamTest, PolledTransportWithoutReadyRecoversFromBackpressure)
{
    fake_link link;
    link.budget = 0; // simulate EAGAIN / ENOBUFS
    std::uint8_t staging[1024];
    stream_sink s;
    stream_sink_config cfg;
    cfg.datagram = true;
    cfg.transport_notifies = false;
    ASSERT_EQ(s.init(link.t(false), staging, sizeof staging, cfg), status::ok);
    ASSERT_EQ(feed(s, 1), status::ok);
    EXPECT_EQ(s.state(), link_state::waiting);
    EXPECT_EQ(s.flush(), status::would_block);

    // Without notify_writable() and with ready == nullptr, poll() must retry and deliver.
    link.budget = 1u << 30;
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(s.state(), link_state::writable);
    EXPECT_EQ(receive(link.wire), sent);
}

TEST_F(StreamTest, DatagramTransportErrorCountsFailedWithoutWedging)
{
    struct err_link
    {
        unsigned calls = 0;
        std::vector<std::uint8_t> wire;
        static std::size_t write(void* c, const std::uint8_t* d, std::size_t n) noexcept
        {
            auto* self = static_cast<err_link*>(c);
            ++self->calls;
            if (self->calls == 1)
            {
                return k_transport_error;
            }
            self->wire.insert(self->wire.end(), d, d + n);
            return n;
        }
    } link;
    std::uint8_t staging[1024];
    stream_sink s;
    stream_sink_config cfg;
    cfg.datagram = true;
    ASSERT_EQ(s.init({&err_link::write, nullptr, &link}, staging, sizeof staging, cfg), status::ok);
    ASSERT_EQ(feed(s, 1), status::ok);
    ASSERT_EQ(feed(s, 2), status::ok);
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(s.stats().failed, 1U);
    EXPECT_EQ(s.stream_statistics().bytes_written, link.wire.size());
    auto got = receive(link.wire);
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(got[0], sent[1]);
}

TEST(MemorySink, FramesReadBackAsCapture)
{
    alignas(8) std::uint8_t mem[2048]{};
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
    log::logger lg;
    ASSERT_EQ(lg.init(ring), status::ok);
    std::uint8_t store[256];
    memory_sink ms;
    ASSERT_EQ(ms.init(store, sizeof store), status::ok);
    std::vector<std::vector<std::uint8_t>> kept;
    unsigned dropped = 0;
    for (unsigned i = 0; i < 30; ++i)
    {
        ASSERT_EQ(lg.emit_text(5, level::info, 0, "line"), status::ok);
        auto v = ring.peek();
        wire::parsed_record p{};
        ASSERT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
        if (ms.offer(p, {v.data, v.size}) == status::ok)
        {
            kept.emplace_back(v.data, v.data + v.size);
        }
        else
        {
            ++dropped;
        }
        ring.pop();
    }
    EXPECT_GT(dropped, 0U);
    EXPECT_EQ(ms.stats().dropped, dropped);
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[7];
    EXPECT_EQ(ms.frames_available(), kept.size());
    std::size_t n = 0;
    while ((n = ms.read(chunk, sizeof chunk)) != 0)
    {
        bytes.insert(bytes.end(), chunk, chunk + n);
    }
    EXPECT_EQ(receive(bytes), kept);
    EXPECT_EQ(ms.bytes_available(), 0U);
}
