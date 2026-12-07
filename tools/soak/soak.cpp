// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Integrity soak for the logging pipeline: N producer threads emit through the CLIO_LOG_M
// macros into one mpsc_ring while a consumer thread drains it. Every record is parsed,
// COBS/CRC framed and unframed, and its arguments checked:
//   - (producer, per-producer counter, check word) must be consistent: no corruption;
//   - per-producer counters strictly increase: no reordering or duplication within a producer;
//   - attempted == accepted + dropped and delivered == accepted: no silent loss.
// Runs until --ops operations have been attempted or --seconds have elapsed.
// --self-test 1 also checks that the verifier catches a deliberately corrupted record.

#define CLIO_MODULE_NAME soak
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <thread>
#include <vector>

namespace
{
constexpr unsigned k_max_producers = 32;

std::uint64_t check_word(std::uint64_t producer, std::uint64_t counter)
{
    std::uint64_t x = (producer << 56U) ^ counter ^ 0x9E3779B97F4A7C15ULL;
    x ^= x >> 31U;
    x *= 0xBF58476D1CE4E5B9ULL;
    return x ^ (x >> 29U);
}

struct producer_state
{
    std::atomic<std::uint64_t> attempted{0};
    std::uint64_t delivered = 0; // consumer only
    std::uint64_t last_counter = 0;
    bool seen = false;
};

producer_state g_prod[k_max_producers];
std::atomic<bool> g_stop{false};
std::atomic<std::uint64_t> g_failures{0};
bool g_self_test = false;
bool g_quiet = false;
bool g_self_test_detected = false;
std::uint64_t g_seen = 0;

void fail(const char* what, std::uint64_t a = 0, std::uint64_t b = 0)
{
    if (g_failures.fetch_add(1) < 10 && !g_quiet)
    {
        std::fprintf(stderr, "INTEGRITY FAILURE: %s (%" PRIu64 ", %" PRIu64 ")\n", what, a, b);
    }
}

void producer(unsigned id, std::uint64_t first, std::uint64_t quota)
{
    auto& st = g_prod[id];
    [[maybe_unused]] const char* const label = (id & 1U) ? "odd" : "even";
    for (std::uint64_t c = first; c < first + quota && !g_stop.load(std::memory_order_relaxed); ++c)
    {
        st.attempted.fetch_add(1, std::memory_order_relaxed);
        // Mix of record shapes: three integers, or three integers and a string.
        if ((c & 7U) == 0U)
        {
            CLIO_LOG_M(soak, INFO, "p={} c={} k={} s={}", id, c, check_word(id, c), label);
        }
        else
        {
            CLIO_LOG_M(soak, INFO, "p={} c={} k={}", id, c, check_word(id, c));
        }
    }
}

bool read_uint(clio::wire::reader& r, std::uint64_t& v)
{
    std::uint8_t t = 0;
    return r.u8(t) && t == static_cast<std::uint8_t>(clio::wire::tag::uint) && r.uleb(v);
}

void verify(const std::uint8_t* rec, std::size_t n)
{
    // Frame and unframe: exercises COBS + CRC on every record.
    static std::uint8_t frame[clio::wire::cobs_max_encoded(CLIO_MAX_EVENT_SIZE + 4) + 1];
    static std::uint8_t back[CLIO_MAX_EVENT_SIZE + 8];
    const std::size_t f = clio::wire::frame_record({rec, n}, frame, sizeof frame);
    clio::status st{};
    const std::size_t b = f ? clio::wire::unframe_record({frame, f - 1}, back, sizeof back, st) : 0;
    if (b != n || std::memcmp(back, rec, n) != 0)
    {
        fail("frame round trip", n, b);
        return;
    }
    clio::wire::parsed_record pr{};
    if (clio::wire::parse_record({rec, n}, pr) != clio::status::ok)
    {
        fail("parse_record", n);
        return;
    }
    clio::wire::reader r(pr.args.data, pr.args.size);
    std::uint64_t p = 0, c = 0, k = 0;
    if (!read_uint(r, p) || !read_uint(r, c) || !read_uint(r, k) || p >= k_max_producers)
    {
        fail("argument decode", p, c);
        return;
    }
    if (k != check_word(p, c))
    {
        fail("check word mismatch", p, c);
        return;
    }
    if (r.remaining() != 0U)
    {
        // Optional fourth argument: the producer's label string.
        std::uint8_t t = 0;
        std::uint64_t len = 0;
        clio::bytes_view text{};
        const char* expect = (p & 1U) ? "odd" : "even";
        if (!r.u8(t) || t != static_cast<std::uint8_t>(clio::wire::tag::str) || !r.uleb(len) ||
            !r.take(static_cast<std::size_t>(len), text) || len != std::strlen(expect) ||
            std::memcmp(text.data, expect, text.size) != 0 || r.remaining() != 0U)
        {
            fail("label argument", p, c);
            return;
        }
    }
    auto& st2 = g_prod[p];
    if (st2.seen && c <= st2.last_counter)
    {
        fail("per-producer order", p, c);
    }
    st2.seen = true;
    st2.last_counter = c;
    ++st2.delivered;
}

std::uint64_t consume(clio::buffer::mpsc_ring& ring)
{
    std::uint64_t n = 0;
    for (;;)
    {
        const auto v = ring.peek();
        if (v.data == nullptr)
        {
            return n;
        }
        if (g_self_test && ++g_seen == 1000U)
        {
            // Self-test: verify a copy with one flipped bit in the last argument byte. The
            // verifier must report it (CRC is recomputed by framing, so only the check word
            // or argument decoding can catch it).
            std::uint8_t copy[CLIO_MAX_EVENT_SIZE];
            std::memcpy(copy, v.data, v.size);
            copy[v.size - 1U] ^= 0x01U;
            const std::uint64_t before = g_failures.load();
            g_quiet = true;
            verify(copy, v.size);
            g_quiet = false;
            g_self_test_detected = g_failures.load() > before;
            g_failures.store(before);
        }
        verify(v.data, v.size);
        ring.pop();
        ++n;
    }
}
} // namespace

int main(int argc, char** argv)
{
    std::uint64_t ops = 10'000'000;
    double seconds = 0;
    unsigned producers = 4;
    std::uint32_t ring_bytes = 1U << 16U;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        if (!std::strcmp(argv[i], "--ops"))
            ops = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--seconds"))
            seconds = std::strtod(argv[i + 1], nullptr);
        else if (!std::strcmp(argv[i], "--producers"))
            producers = static_cast<unsigned>(std::strtoul(argv[i + 1], nullptr, 10));
        else if (!std::strcmp(argv[i], "--ring"))
            ring_bytes = static_cast<std::uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
        else if (!std::strcmp(argv[i], "--self-test"))
            g_self_test = std::strtoul(argv[i + 1], nullptr, 10) != 0;
    }
    if (producers == 0 || producers > k_max_producers)
    {
        std::fprintf(stderr, "--producers must be 1..%u\n", k_max_producers);
        return 2;
    }
    if (seconds > 0)
    {
        ops = UINT64_MAX / 2; // time-bounded
    }

    std::vector<std::uint32_t> mem(ring_bytes / 4);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size (power of two, >= 64)\n");
        return 2;
    }
    // The logger's statistics are 32-bit, so the run is split into epochs of at most
    // k_epoch operations, each with a fresh logger whose counters are reconciled exactly.
    constexpr std::uint64_t k_epoch = 1'000'000'000ULL;
    static std::optional<clio::log::logger> log;
    const auto t0 = std::chrono::steady_clock::now();
    std::uint64_t attempted = 0, accepted = 0, dropped = 0, delivered = 0, epochs = 0;
    std::uint64_t next_counter[k_max_producers];
    for (auto& c : next_counter)
    {
        c = 1;
    }
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load())
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true);
                    }
                }
            });
    }
    while (attempted < ops && !g_stop.load())
    {
        const std::uint64_t epoch_ops = std::min(k_epoch, ops - attempted);
        log.emplace();
        (void)log->init(ring);
        clio::log::install(&*log);
        std::uint64_t before_attempted = 0, before_delivered = 0;
        for (unsigned p = 0; p < producers; ++p)
        {
            before_attempted += g_prod[p].attempted;
            before_delivered += g_prod[p].delivered;
        }
        std::atomic<bool> producers_done{false};
        std::thread consumer(
            [&]
            {
                while (!producers_done.load(std::memory_order_acquire))
                {
                    if (consume(ring) == 0)
                    {
                        std::this_thread::yield();
                    }
                }
                consume(ring);
            });
        std::vector<std::thread> threads;
        for (unsigned p = 0; p < producers; ++p)
        {
            const std::uint64_t quota = epoch_ops / producers + (p < epoch_ops % producers ? 1 : 0);
            threads.emplace_back(producer, p, next_counter[p], quota);
            next_counter[p] += quota;
        }
        for (auto& t : threads)
        {
            t.join();
        }
        producers_done.store(true, std::memory_order_release);
        consumer.join();
        clio::log::install(nullptr);

        std::uint64_t ea = 0, ed = 0;
        for (unsigned p = 0; p < producers; ++p)
        {
            ea += g_prod[p].attempted;
            ed += g_prod[p].delivered;
        }
        ea -= before_attempted;
        ed -= before_delivered;
        const auto ls = log->stats();
        if (ls.emitted + std::uint64_t{ls.dropped} != ea)
        {
            fail("emitted + dropped != attempted", ls.emitted + std::uint64_t{ls.dropped}, ea);
        }
        if (ed != ls.emitted)
        {
            fail("delivered != emitted", ed, ls.emitted);
        }
        attempted += ea;
        accepted += ls.emitted;
        dropped += ls.dropped;
        delivered += ed;
        ++epochs;
    }
    g_stop.store(true);
    if (timer.joinable())
    {
        timer.join();
    }
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const auto rs = ring.stats();
    std::printf("soak: producers=%u ring=%u epochs=%" PRIu64 " elapsed=%.1fs\n", producers,
                ring_bytes, epochs, elapsed);
    std::printf("soak: attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered=%" PRIu64 " (%.2f Mops/s)\n",
                attempted, accepted, dropped, delivered,
                static_cast<double>(attempted) / elapsed / 1e6);
    std::printf("soak: ring high_water=%u corrupt=%d\n", rs.high_water, ring.corrupt() ? 1 : 0);
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }
    if (attempted == 0)
    {
        fail("nothing attempted");
    }
    if (g_self_test)
    {
        std::printf("soak: self-test (one corrupted record copy) %s\n",
                    g_self_test_detected ? "detected" : "NOT DETECTED");
        if (!g_self_test_detected)
        {
            fail("self-test corruption not detected");
        }
    }
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}
