// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Integrity soak & realistic workload qualification runner for Clio.
//
// Workloads (--workload <mode>):
//   overload         (default) Sustained saturation with exact drop accounting and integrity
//   checks. loss-free        Paced producers within consumer capacity: asserts 0 drops, 100%
//   delivery,
//                    and reports p50/p99/max producer emit latency in ns.
//   bursty           Alternating high-rate burst windows (exceeding ring) and quiet drain/recovery
//                    windows: verifies exact drop accounting during bursts and 0 drops in recovery.
//   mixed-priority   High-priority ERROR/CRITICAL + low-priority DEBUG/INFO producers with ring
//                    priority_reserve: verifies high-priority survival and exact priority_dropped.
//   stalled-consumer Consumer stalls periodically then resumes: verifies bounded non-blocking
//                    producers, exact drop accounting, and clean post-stall recovery.
//   multi-subsystem  Integrated run exercising logging ring + dispatcher + stream_sink (disconnect
//                    / reconnect fault injection) + flight recorder + metrics + profiler +
//                    persistent NOR flash journal remount recovery.
//
// Uses a single persistent clio::log::logger instance for the entire run, accumulating 64-bit
// totals via logger::take_stats() without ever reconstructing the logger.

#define CLIO_MODULE_NAME soak
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/journal/journal.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"
#include "clio/metrics/export.hpp"
#include "clio/metrics/registry.hpp"
#include "clio/profile/export.hpp"
#include "clio/profile/host_clock.hpp"
#include "clio/profile/profiler.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace
{

constexpr unsigned k_max_producers = 32;
constexpr std::uint64_t k_default_seed = 0x5EED123456789ABCULL;

struct rng64
{
    std::uint64_t state;
    explicit rng64(std::uint64_t s) noexcept
        : state(s)
    {
    }
    std::uint64_t next() noexcept
    {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }
};

std::uint64_t g_seed = k_default_seed;

std::uint64_t check_word(std::uint64_t producer, std::uint64_t counter) noexcept
{
    std::uint64_t x = (producer << 56U) ^ counter ^ g_seed ^ 0x9E3779B97F4A7C15ULL;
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

struct stats_accum
{
    std::uint64_t emitted = 0;
    std::uint64_t dropped = 0;
    std::uint64_t truncated = 0;
    std::uint64_t priority_dropped = 0;

    void absorb(const clio::log::logger_stats& d) noexcept
    {
        emitted += d.emitted;
        dropped += d.dropped;
        truncated += d.truncated;
        priority_dropped += d.priority_dropped;
    }
};

producer_state g_prod[k_max_producers];
std::atomic<bool> g_stop{false};
std::atomic<std::uint64_t> g_failures{0};
bool g_self_test = false;
bool g_quiet = false;
bool g_self_test_detected = false;
std::uint64_t g_seen = 0;

void reset_globals() noexcept
{
    for (auto& p : g_prod)
    {
        p.attempted.store(0, std::memory_order_relaxed);
        p.delivered = 0;
        p.last_counter = 0;
        p.seen = false;
    }
    g_stop.store(false, std::memory_order_relaxed);
    g_failures.store(0, std::memory_order_relaxed);
    g_self_test_detected = false;
    g_seen = 0;
}

void fail(const char* what, std::uint64_t a = 0, std::uint64_t b = 0) noexcept
{
    if (g_failures.fetch_add(1) < 10 && !g_quiet)
    {
        std::fprintf(stderr, "INTEGRITY FAILURE: %s (%" PRIu64 ", %" PRIu64 ")\n", what, a, b);
    }
}

bool read_uint(clio::wire::reader& r, std::uint64_t& v) noexcept
{
    std::uint8_t t = 0;
    return r.u8(t) && t == static_cast<std::uint8_t>(clio::wire::tag::uint) && r.uleb(v);
}

void verify_log_record(const clio::wire::parsed_record& pr, const std::uint8_t* rec,
                       std::size_t n) noexcept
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

void verify(const std::uint8_t* rec, std::size_t n) noexcept
{
    clio::wire::parsed_record pr{};
    if (clio::wire::parse_record({rec, n}, pr) != clio::status::ok)
    {
        fail("parse_record", n);
        return;
    }
    verify_log_record(pr, rec, n);
}

std::uint64_t consume(clio::buffer::mpsc_ring& ring) noexcept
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

void emit_sample_record(unsigned id, std::uint64_t c, rng64& rng) noexcept
{
    [[maybe_unused]] const char* const label = (id & 1U) ? "odd" : "even";
    if ((rng.next() & 7U) == 0U)
    {
        CLIO_LOG_M(soak, INFO, "p={} c={} k={} s={}", id, c, check_word(id, c), label);
    }
    else
    {
        CLIO_LOG_M(soak, INFO, "p={} c={} k={}", id, c, check_word(id, c));
    }
}

enum class workload_kind
{
    overload,
    loss_free,
    bursty,
    mixed_priority,
    stalled_consumer,
    multi_subsystem,
    mixed_endurance,
};

bool parse_workload(const char* name, workload_kind& out) noexcept
{
    if (!std::strcmp(name, "overload"))
    {
        out = workload_kind::overload;
        return true;
    }
    if (!std::strcmp(name, "loss-free"))
    {
        out = workload_kind::loss_free;
        return true;
    }
    if (!std::strcmp(name, "bursty"))
    {
        out = workload_kind::bursty;
        return true;
    }
    if (!std::strcmp(name, "mixed-priority"))
    {
        out = workload_kind::mixed_priority;
        return true;
    }
    if (!std::strcmp(name, "stalled-consumer"))
    {
        out = workload_kind::stalled_consumer;
        return true;
    }
    if (!std::strcmp(name, "multi-subsystem"))
    {
        out = workload_kind::multi_subsystem;
        return true;
    }
    if (!std::strcmp(name, "mixed-endurance"))
    {
        out = workload_kind::mixed_endurance;
        return true;
    }
    return false;
}

const char* workload_name(workload_kind w) noexcept
{
    switch (w)
    {
        case workload_kind::overload: return "overload";
        case workload_kind::loss_free: return "loss-free";
        case workload_kind::bursty: return "bursty";
        case workload_kind::mixed_priority: return "mixed-priority";
        case workload_kind::stalled_consumer: return "stalled-consumer";
        case workload_kind::multi_subsystem: return "multi-subsystem";
        case workload_kind::mixed_endurance: return "mixed-endurance";
    }
    return "unknown";
}

// Simple NOR-compliant in-memory flash storage for the multi-subsystem workload.
class nor_mem_storage final : public clio::journal::storage
{
public:
    nor_mem_storage(std::uint32_t blocks, std::uint32_t erase_size, std::uint32_t program_size)
        : m_geom{blocks * erase_size, 1, program_size, erase_size, 0xFF, true, true}
        , m_mem(std::size_t{blocks} * erase_size, 0xFF)
        , m_prog(std::size_t{blocks} * (erase_size / program_size), 0)
    {
    }

    [[nodiscard]] clio::journal::geometry geom() const noexcept override
    {
        return m_geom;
    }

    clio::status read(std::uint32_t addr, void* dst, std::size_t n) noexcept override
    {
        if (addr + n > m_mem.size())
        {
            ++violations;
            return clio::status::invalid_argument;
        }
        std::memcpy(dst, m_mem.data() + addr, n);
        return clio::status::ok;
    }

    clio::status program(std::uint32_t addr, const void* src, std::size_t n) noexcept override
    {
        if (addr % m_geom.program_size != 0 || n % m_geom.program_size != 0 ||
            addr + n > m_mem.size())
        {
            ++violations;
            return clio::status::invalid_argument;
        }
        for (std::uint32_t u = addr / m_geom.program_size;
             u < (addr + static_cast<std::uint32_t>(n)) / m_geom.program_size; ++u)
        {
            if (m_prog[u] != 0)
            {
                ++violations;
            }
            m_prog[u] = 1;
        }
        const auto* s = static_cast<const std::uint8_t*>(src);
        for (std::size_t i = 0; i < n; ++i)
        {
            if ((m_mem[addr + i] & s[i]) != s[i])
            {
                ++violations;
            }
            m_mem[addr + i] = static_cast<std::uint8_t>(m_mem[addr + i] & s[i]);
        }
        return clio::status::ok;
    }

    clio::status erase(std::uint32_t block_addr) noexcept override
    {
        if (block_addr % m_geom.erase_size != 0 || block_addr + m_geom.erase_size > m_mem.size())
        {
            ++violations;
            return clio::status::invalid_argument;
        }
        std::memset(m_mem.data() + block_addr, 0xFF, m_geom.erase_size);
        const std::uint32_t first_u = block_addr / m_geom.program_size;
        const std::uint32_t count_u = m_geom.erase_size / m_geom.program_size;
        std::fill(m_prog.begin() + first_u, m_prog.begin() + first_u + count_u, 0);
        return clio::status::ok;
    }

    std::uint64_t violations = 0;

private:
    clio::journal::geometry m_geom{};
    std::vector<std::uint8_t> m_mem;
    std::vector<std::uint8_t> m_prog;
};

// Simulated flaky byte stream transport with COBS frame decoding on the receiver side.
struct flaky_transport
{
    rng64 rng;
    bool connected = true;
    std::uint64_t write_calls = 0;
    std::uint64_t frames_decoded = 0;
    std::uint64_t frame_errors = 0;
    std::vector<std::uint8_t> rx_buf;

    explicit flaky_transport(std::uint64_t seed)
        : rng(seed)
    {
        rx_buf.reserve(512);
    }

    static std::size_t write_cb(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
    {
        auto* self = static_cast<flaky_transport*>(ctx);
        ++self->write_calls;
        if (!self->connected || len == 0)
        {
            return 0;
        }
        // Deterministically exercise short writes ~25% of the time.
        std::size_t take = len;
        if ((self->rng.next() & 3U) == 0U && len > 4U)
        {
            take = 1U + static_cast<std::size_t>(self->rng.next() % (len - 1U));
        }
        for (std::size_t i = 0; i < take; ++i)
        {
            const std::uint8_t b = data[i];
            if (b == 0x00U)
            {
                if (!self->rx_buf.empty())
                {
                    std::uint8_t decoded[CLIO_MAX_EVENT_SIZE + 8];
                    clio::status st{};
                    const std::size_t n = clio::wire::unframe_record(
                        {self->rx_buf.data(), self->rx_buf.size()}, decoded, sizeof decoded, st);
                    if (n > 0 && st == clio::status::ok)
                    {
                        ++self->frames_decoded;
                    }
                    else
                    {
                        // A partial frame cut by a disconnect is expected to be discarded by
                        // stream_sink on reconnect (preceded by 0x00 resync delimiter); any
                        // residue before the 0x00 is ignored, not fatal.
                        ++self->frame_errors;
                    }
                    self->rx_buf.clear();
                }
            }
            else if (self->rx_buf.size() < CLIO_MAX_EVENT_SIZE * 2U)
            {
                self->rx_buf.push_back(b);
            }
        }
        return take;
    }

    static bool ready_cb(void* ctx) noexcept
    {
        return static_cast<flaky_transport*>(ctx)->connected;
    }
};

// Dispatcher sink that verifies log records, counts metrics/profile/loss records, and persists
// high-priority records into the flash journal.
class multi_verify_sink final : public clio::sinks::sink
{
public:
    clio::journal::journal* jr = nullptr;
    std::uint64_t log_records = 0;
    std::uint64_t metric_records = 0;
    std::uint64_t profile_records = 0;
    std::uint64_t loss_records = 0;
    std::uint64_t journal_appends = 0;

    clio::status consume(const clio::wire::parsed_record& rec,
                         clio::bytes_view raw) noexcept override
    {
        switch (rec.h.k)
        {
            case clio::wire::kind::log:
                verify_log_record(rec, raw.data, raw.size);
                ++log_records;
                if (jr != nullptr && rec.h.lvl >= CLIO_LEVEL_ERROR)
                {
                    if (jr->append(raw) == clio::status::ok)
                    {
                        ++journal_appends;
                    }
                }
                break;
            case clio::wire::kind::metric: ++metric_records; break;
            case clio::wire::kind::profile: ++profile_records; break;
            case clio::wire::kind::loss: ++loss_records; break;
            default: break;
        }
        return clio::status::ok;
    }
};

int run_overload(std::uint64_t ops, double seconds, unsigned producers, std::uint32_t ring_bytes)
{
    std::vector<std::uint32_t> mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size (power of two, >= 64)\n");
        return 2;
    }
    clio::log::logger log;
    (void)log.init(ring);
    clio::log::install(&log);

    const auto t0 = std::chrono::steady_clock::now();
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true, std::memory_order_relaxed);
                    }
                }
            });
    }

    stats_accum acc{};
    std::atomic<bool> producers_done{false};
    std::thread consumer(
        [&]
        {
            std::uint64_t polls = 0;
            while (!producers_done.load(std::memory_order_acquire))
            {
                if (consume(ring) == 0)
                {
                    std::this_thread::yield();
                }
                if ((++polls & 255U) == 0U)
                {
                    acc.absorb(log.take_stats());
                }
            }
            consume(ring);
            acc.absorb(log.take_stats());
        });

    std::vector<std::thread> threads;
    for (unsigned p = 0; p < producers; ++p)
    {
        const std::uint64_t quota = ops / producers + (p < ops % producers ? 1 : 0);
        threads.emplace_back(
            [p, quota]
            {
                rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL));
                auto& st = g_prod[p];
                for (std::uint64_t c = 1; c <= quota && !g_stop.load(std::memory_order_relaxed);
                     ++c)
                {
                    st.attempted.fetch_add(1, std::memory_order_relaxed);
                    emit_sample_record(p, c, rng);
                }
            });
    }
    for (auto& t : threads)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();
    clio::log::install(nullptr);
    g_stop.store(true, std::memory_order_relaxed);
    if (timer.joinable())
    {
        timer.join();
    }

    std::uint64_t attempted = 0, delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        delivered += g_prod[p].delivered;
    }
    if (acc.emitted + acc.dropped != attempted)
    {
        fail("emitted + dropped != attempted", acc.emitted + acc.dropped, attempted);
    }
    if (delivered != acc.emitted)
    {
        fail("delivered != emitted", delivered, acc.emitted);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }
    if (attempted == 0)
    {
        fail("nothing attempted");
    }
    if (g_self_test && !g_self_test_detected)
    {
        fail("self-test corruption not detected");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    const auto rs = ring.stats();
    std::printf("soak: workload=overload seed=%" PRIu64 " producers=%u ring=%u elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, elapsed);
    std::printf("soak: attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered=%" PRIu64 " (%.2f Mops/s)\n",
                attempted, acc.emitted, acc.dropped, delivered,
                static_cast<double>(attempted) / elapsed / 1e6);
    std::printf("soak: ring high_water=%u corrupt=%d\n", rs.high_water, ring.corrupt() ? 1 : 0);
    if (g_self_test)
    {
        std::printf("soak: self-test (one corrupted record copy) %s\n",
                    g_self_test_detected ? "detected" : "NOT DETECTED");
    }
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

int run_loss_free(std::uint64_t ops, double seconds, unsigned producers, std::uint32_t ring_bytes)
{
    std::vector<std::uint32_t> mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size (power of two, >= 64)\n");
        return 2;
    }
    clio::log::logger log;
    (void)log.init(ring);
    clio::log::install(&log);

    const auto t0 = std::chrono::steady_clock::now();
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true, std::memory_order_relaxed);
                    }
                }
            });
    }

    stats_accum acc{};
    std::atomic<bool> producers_done{false};
    std::thread consumer(
        [&]
        {
            std::uint64_t polls = 0;
            while (!producers_done.load(std::memory_order_acquire))
            {
                if (consume(ring) == 0)
                {
                    std::this_thread::yield();
                }
                if ((++polls & 255U) == 0U)
                {
                    acc.absorb(log.take_stats());
                }
            }
            consume(ring);
            acc.absorb(log.take_stats());
        });

    constexpr std::size_t k_max_samples = 200'000;
    std::vector<std::vector<std::uint64_t>> prod_latencies(producers);
    std::vector<std::thread> threads;
    for (unsigned p = 0; p < producers; ++p)
    {
        const std::uint64_t quota = ops / producers + (p < ops % producers ? 1 : 0);
        prod_latencies[p].reserve(
            static_cast<std::size_t>(std::min<std::uint64_t>(quota, k_max_samples)));
        threads.emplace_back(
            [&, p, quota]
            {
                rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL));
                auto& st = g_prod[p];
                auto& lats = prod_latencies[p];
                for (std::uint64_t c = 1; c <= quota && !g_stop.load(std::memory_order_relaxed);
                     ++c)
                {
                    st.attempted.fetch_add(1, std::memory_order_relaxed);
                    const auto ts0 = std::chrono::steady_clock::now();
                    emit_sample_record(p, c, rng);
                    const auto ts1 = std::chrono::steady_clock::now();
                    if (lats.size() < k_max_samples)
                    {
                        lats.push_back(static_cast<std::uint64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(ts1 - ts0)
                                .count()));
                    }
                    // Pace producers so consumer stays ahead even under sanitizers/TSan.
                    if ((c & 7U) == 0U)
                    {
                        std::this_thread::sleep_for(std::chrono::microseconds(100));
                    }
                }
            });
    }
    for (auto& t : threads)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();
    clio::log::install(nullptr);
    g_stop.store(true, std::memory_order_relaxed);
    if (timer.joinable())
    {
        timer.join();
    }

    std::vector<std::uint64_t> all_lat;
    for (const auto& v : prod_latencies)
    {
        all_lat.insert(all_lat.end(), v.begin(), v.end());
    }
    std::sort(all_lat.begin(), all_lat.end());
    const std::uint64_t p50 = all_lat.empty() ? 0 : all_lat[all_lat.size() / 2U];
    const std::uint64_t p99 = all_lat.empty() ? 0 : all_lat[(all_lat.size() * 99U) / 100U];
    const std::uint64_t pmax = all_lat.empty() ? 0 : all_lat.back();

    std::uint64_t attempted = 0, delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        delivered += g_prod[p].delivered;
    }
    if (acc.dropped != 0)
    {
        fail("loss-free workload had drops", acc.dropped, attempted);
    }
    if (acc.emitted != attempted || delivered != attempted)
    {
        fail("loss-free delivery mismatch", delivered, attempted);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("soak: workload=loss-free seed=%" PRIu64 " producers=%u ring=%u elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, elapsed);
    std::printf("soak: attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered=%" PRIu64 "\n",
                attempted, acc.emitted, acc.dropped, delivered);
    std::printf("soak: producer_latency_ns p50=%" PRIu64 " p99=%" PRIu64 " max=%" PRIu64
                " (samples=%zu)\n",
                p50, p99, pmax, all_lat.size());
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

int run_bursty(std::uint64_t ops, double seconds, unsigned producers, std::uint32_t ring_bytes)
{
    std::vector<std::uint32_t> mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size (power of two, >= 64)\n");
        return 2;
    }
    clio::log::logger log;
    (void)log.init(ring);
    clio::log::install(&log);

    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> stop_consumer{false};
    std::atomic<std::uint64_t> drain_req{0};
    std::atomic<std::uint64_t> drain_ack{0};
    std::thread consumer(
        [&]
        {
            while (!stop_consumer.load(std::memory_order_acquire))
            {
                if (consume(ring) == 0)
                {
                    const std::uint64_t req = drain_req.load(std::memory_order_acquire);
                    if (req != drain_ack.load(std::memory_order_relaxed) && ring.empty())
                    {
                        drain_ack.store(req, std::memory_order_release);
                    }
                    std::this_thread::yield();
                }
            }
            consume(ring);
        });

    auto wait_drained = [&]
    {
        const std::uint64_t next = drain_req.load(std::memory_order_relaxed) + 1U;
        drain_req.store(next, std::memory_order_release);
        while (drain_ack.load(std::memory_order_acquire) < next)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    };

    constexpr unsigned k_default_cycles = 5;
    std::uint64_t next_c[k_max_producers];
    for (auto& c : next_c)
    {
        c = 1;
    }
    stats_accum burst_acc{};
    stats_accum recovery_acc{};
    unsigned cycles_run = 0;
    const std::uint64_t burst_ops_per_cycle =
        seconds > 0 ? std::max<std::uint64_t>(producers * 500U, 200'000U)
                    : std::max<std::uint64_t>(producers * 500U, ops / k_default_cycles);
    const std::uint64_t recovery_per_prod = 24;

    while (!g_stop.load(std::memory_order_relaxed))
    {
        if (seconds > 0)
        {
            if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >=
                seconds)
            {
                break;
            }
        }
        else if (cycles_run >= k_default_cycles)
        {
            break;
        }

        // Phase 1: High-rate burst exceeding ring capacity.
        {
            std::vector<std::thread> threads;
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t q =
                    burst_ops_per_cycle / producers + (p < burst_ops_per_cycle % producers ? 1 : 0);
                const std::uint64_t first = next_c[p];
                next_c[p] += q;
                threads.emplace_back(
                    [p, first, q, cycles_run]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL) ^
                                  std::uint64_t{cycles_run});
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + q; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                        }
                    });
            }
            for (auto& t : threads)
            {
                t.join();
            }
        }
        // Drain window: wait until consumer empties the ring completely.
        wait_drained();
        burst_acc.absorb(log.take_stats());

        // Phase 2: Quiet recovery window — paced emissions must experience 0 drops.
        {
            std::vector<std::thread> threads;
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += recovery_per_prod;
                threads.emplace_back(
                    [p, first, cycles_run]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 17U} * 0xBF58476D1CE4E5B9ULL) ^
                                  std::uint64_t{cycles_run});
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + recovery_per_prod; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                            if ((c & 3U) == 0U)
                            {
                                std::this_thread::sleep_for(std::chrono::microseconds(150));
                            }
                        }
                    });
            }
            for (auto& t : threads)
            {
                t.join();
            }
        }
        wait_drained();
        recovery_acc.absorb(log.take_stats());
        ++cycles_run;
    }

    stop_consumer.store(true, std::memory_order_release);
    consumer.join();
    clio::log::install(nullptr);

    std::uint64_t attempted = 0, delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        delivered += g_prod[p].delivered;
    }
    const std::uint64_t total_accepted = burst_acc.emitted + recovery_acc.emitted;
    const std::uint64_t total_dropped = burst_acc.dropped + recovery_acc.dropped;
    if (total_accepted + total_dropped != attempted)
    {
        fail("bursty emitted + dropped != attempted", total_accepted + total_dropped, attempted);
    }
    if (delivered != total_accepted)
    {
        fail("bursty delivered != emitted", delivered, total_accepted);
    }
    if (recovery_acc.dropped != 0)
    {
        fail("bursty recovery window had drops", recovery_acc.dropped, recovery_acc.emitted);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("soak: workload=bursty seed=%" PRIu64
                " producers=%u ring=%u cycles=%u elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, cycles_run, elapsed);
    std::printf("soak: burst accepted=%" PRIu64 " dropped=%" PRIu64 " | recovery accepted=%" PRIu64
                " dropped=%" PRIu64 "\n",
                burst_acc.emitted, burst_acc.dropped, recovery_acc.emitted, recovery_acc.dropped);
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

int run_mixed_priority(std::uint64_t ops, double seconds, unsigned producers,
                       std::uint32_t ring_bytes)
{
    const std::uint32_t prio_reserve = ring_bytes / 4U;
    std::vector<std::uint32_t> mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes, prio_reserve) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size for mixed-priority (power of two, >= 256)\n");
        return 2;
    }
    clio::log::logger log;
    (void)log.init(ring);
    log.set_priority_level(clio::level::error);
    clio::log::install(&log);

    const unsigned high_producers = producers >= 2 ? 1U : 0U;
    const auto t0 = std::chrono::steady_clock::now();
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true, std::memory_order_relaxed);
                    }
                }
            });
    }

    stats_accum acc{};
    std::atomic<bool> producers_done{false};
    std::atomic<std::uint64_t> high_consumed{0};
    std::thread consumer(
        [&]
        {
            std::uint64_t polls = 0;
            while (!producers_done.load(std::memory_order_acquire))
            {
                if (consume(ring) == 0)
                {
                    std::this_thread::yield();
                }
                else if (high_producers > 0)
                {
                    std::uint64_t hc = 0;
                    for (unsigned hp = 0; hp < high_producers; ++hp)
                    {
                        hc += g_prod[hp].delivered;
                    }
                    high_consumed.store(hc, std::memory_order_release);
                }
                if ((++polls & 255U) == 0U)
                {
                    acc.absorb(log.take_stats());
                }
            }
            consume(ring);
            acc.absorb(log.take_stats());
        });

    std::atomic<std::uint64_t> high_attempted{0};
    std::atomic<std::uint64_t> high_emitted_ok{0};
    std::atomic<std::uint64_t> low_attempted{0};
    std::atomic<std::uint64_t> low_producers_done{0};
    const unsigned low_producers = producers - high_producers;
    // Bound unconsumed high-priority records to half of priority_reserve (each record is <= 64 B
    // aligned) so scheduler preemption of the consumer under sanitizer/CI oversubscription cannot
    // overflow the reserve on its own. Only accepted records count as in-flight, so any defect in
    // priority_reserve still drops high-priority records and trips the >= 90% survival check.
    const std::uint64_t max_high_in_flight = std::max<std::uint64_t>(1U, prio_reserve / 128U);

    std::vector<std::thread> threads;
    for (unsigned p = 0; p < producers; ++p)
    {
        const bool is_high = (p < high_producers);
        const std::uint64_t quota =
            is_high ? std::max<std::uint64_t>(200, ops / 50U) : (ops / std::max(1U, low_producers));
        threads.emplace_back(
            [&, p, is_high, quota]
            {
                rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL));
                auto& st = g_prod[p];
                const clio::detail::site debug_site{1001, 1, CLIO_LEVEL_DEBUG,
                                                    clio::wire::kind::log};
                const clio::detail::site info_site{1002, 1, CLIO_LEVEL_INFO, clio::wire::kind::log};
                const clio::detail::site err_site{2001, 1, CLIO_LEVEL_ERROR, clio::wire::kind::log};
                const clio::detail::site crit_site{2002, 1, CLIO_LEVEL_CRITICAL,
                                                   clio::wire::kind::log};

                for (std::uint64_t c = 1; c <= quota && !g_stop.load(std::memory_order_relaxed);
                     ++c)
                {
                    if (is_high)
                    {
                        while (!g_stop.load(std::memory_order_relaxed) &&
                               high_emitted_ok.load(std::memory_order_relaxed) -
                                       high_consumed.load(std::memory_order_acquire) >=
                                   max_high_in_flight)
                        {
                            std::this_thread::yield();
                        }
                        if (g_stop.load(std::memory_order_relaxed))
                        {
                            break;
                        }
                        st.attempted.fetch_add(1, std::memory_order_relaxed);
                        high_attempted.fetch_add(1, std::memory_order_relaxed);
                        const auto& s = (rng.next() & 1U) ? crit_site : err_site;
                        if (log.emit(s, p, c, check_word(p, c)) == clio::status::ok)
                        {
                            high_emitted_ok.fetch_add(1, std::memory_order_relaxed);
                        }
                        std::this_thread::sleep_for(std::chrono::microseconds(250));
                        if (seconds <= 0 && low_producers > 0 &&
                            low_producers_done.load(std::memory_order_acquire) >= low_producers &&
                            c >= 64)
                        {
                            break;
                        }
                    }
                    else
                    {
                        st.attempted.fetch_add(1, std::memory_order_relaxed);
                        low_attempted.fetch_add(1, std::memory_order_relaxed);
                        const auto& s = (rng.next() & 1U) ? info_site : debug_site;
                        (void)log.emit(s, p, c, check_word(p, c));
                    }
                }
                if (!is_high)
                {
                    low_producers_done.fetch_add(1, std::memory_order_release);
                }
            });
    }
    for (auto& t : threads)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();
    clio::log::install(nullptr);
    g_stop.store(true, std::memory_order_relaxed);
    if (timer.joinable())
    {
        timer.join();
    }

    std::uint64_t attempted = 0, delivered = 0;
    std::uint64_t high_delivered = 0, low_delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        delivered += g_prod[p].delivered;
        if (p < high_producers)
        {
            high_delivered += g_prod[p].delivered;
        }
        else
        {
            low_delivered += g_prod[p].delivered;
        }
    }
    const std::uint64_t ha = high_attempted.load();
    const std::uint64_t la = low_attempted.load();
    const std::uint64_t high_dropped = ha - high_delivered;
    const double high_surv =
        ha ? (100.0 * static_cast<double>(high_delivered) / static_cast<double>(ha)) : 100.0;
    const double low_surv =
        la ? (100.0 * static_cast<double>(low_delivered) / static_cast<double>(la)) : 100.0;

    if (acc.emitted + acc.dropped != attempted)
    {
        fail("mixed-priority emitted + dropped != attempted", acc.emitted + acc.dropped, attempted);
    }
    if (delivered != acc.emitted)
    {
        fail("mixed-priority delivered != emitted", delivered, acc.emitted);
    }
    if (acc.priority_dropped != high_dropped)
    {
        fail("priority_dropped counter mismatch", acc.priority_dropped, high_dropped);
    }
    if (ha > 0 && high_surv < 90.0)
    {
        fail("high-priority survival below 90%", high_delivered, ha);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("soak: workload=mixed-priority seed=%" PRIu64
                " producers=%u ring=%u reserve=%u elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, prio_reserve, elapsed);
    std::printf("soak: high_prio attempted=%" PRIu64 " delivered=%" PRIu64 " dropped=%" PRIu64
                " (%.2f%% survival)\n",
                ha, high_delivered, acc.priority_dropped, high_surv);
    std::printf("soak: low_prio  attempted=%" PRIu64 " delivered=%" PRIu64 " dropped=%" PRIu64
                " (%.2f%% survival)\n",
                la, low_delivered, la - low_delivered, low_surv);
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

int run_stalled_consumer(std::uint64_t ops, double seconds, unsigned producers,
                         std::uint32_t ring_bytes)
{
    std::vector<std::uint32_t> mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem.data(), ring_bytes) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size (power of two, >= 64)\n");
        return 2;
    }
    clio::log::logger log;
    (void)log.init(ring);
    clio::log::install(&log);

    const auto t0 = std::chrono::steady_clock::now();
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true, std::memory_order_relaxed);
                    }
                }
            });
    }

    stats_accum acc{};
    stats_accum recovery_acc{};
    std::atomic<bool> main_done{false};
    std::atomic<bool> stop_consumer{false};
    std::atomic<std::uint64_t> drain_req{0};
    std::atomic<std::uint64_t> drain_ack{0};
    std::atomic<std::uint64_t> stalls{0};
    std::thread consumer(
        [&]
        {
            std::uint64_t since_stall = 0;
            while (!stop_consumer.load(std::memory_order_acquire))
            {
                const std::uint64_t drained = consume(ring);
                since_stall += drained;
                if (!main_done.load(std::memory_order_acquire) && since_stall >= 128 &&
                    stalls.load(std::memory_order_relaxed) < 8)
                {
                    since_stall = 0;
                    stalls.fetch_add(1, std::memory_order_relaxed);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    acc.absorb(log.take_stats());
                }
                else if (drained == 0)
                {
                    const std::uint64_t req = drain_req.load(std::memory_order_acquire);
                    if (req != drain_ack.load(std::memory_order_relaxed) && ring.empty())
                    {
                        if (req == 1U)
                        {
                            acc.absorb(log.take_stats());
                        }
                        else
                        {
                            recovery_acc.absorb(log.take_stats());
                        }
                        drain_ack.store(req, std::memory_order_release);
                    }
                    std::this_thread::yield();
                }
            }
            consume(ring);
            recovery_acc.absorb(log.take_stats());
        });

    auto wait_drained = [&]
    {
        const std::uint64_t next = drain_req.load(std::memory_order_relaxed) + 1U;
        drain_req.store(next, std::memory_order_release);
        while (drain_ack.load(std::memory_order_acquire) < next)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    };

    std::atomic<std::uint64_t> max_emit_ns{0};
    std::uint64_t next_c[k_max_producers];
    std::vector<std::thread> threads;
    for (unsigned p = 0; p < producers; ++p)
    {
        const std::uint64_t quota = ops / producers + (p < ops % producers ? 1 : 0);
        next_c[p] = quota + 1U;
        threads.emplace_back(
            [&, p, quota]
            {
                rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL));
                auto& st = g_prod[p];
                std::uint64_t local_max = 0;
                for (std::uint64_t c = 1; c <= quota && !g_stop.load(std::memory_order_relaxed);
                     ++c)
                {
                    st.attempted.fetch_add(1, std::memory_order_relaxed);
                    const auto ts0 = std::chrono::steady_clock::now();
                    emit_sample_record(p, c, rng);
                    const auto ns = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - ts0)
                            .count());
                    if (ns > local_max)
                    {
                        local_max = ns;
                    }
                }
                std::uint64_t cur = max_emit_ns.load(std::memory_order_relaxed);
                while (local_max > cur && !max_emit_ns.compare_exchange_weak(
                                              cur, local_max, std::memory_order_relaxed))
                {
                }
            });
    }
    for (auto& t : threads)
    {
        t.join();
    }
    main_done.store(true, std::memory_order_release);

    // Wait for consumer to drain cleanly after stalls, then verify clean recovery with 0 drops.
    wait_drained();

    {
        std::vector<std::thread> rec_threads;
        for (unsigned p = 0; p < producers; ++p)
        {
            const std::uint64_t first = next_c[p];
            rec_threads.emplace_back(
                [p, first]
                {
                    rng64 rng(g_seed ^ (std::uint64_t{p + 33U} * 0x94D049BB133111EBULL));
                    auto& st = g_prod[p];
                    for (std::uint64_t c = first; c < first + 24U; ++c)
                    {
                        st.attempted.fetch_add(1, std::memory_order_relaxed);
                        emit_sample_record(p, c, rng);
                        if ((c & 3U) == 0U)
                        {
                            std::this_thread::sleep_for(std::chrono::microseconds(150));
                        }
                    }
                });
        }
        for (auto& t : rec_threads)
        {
            t.join();
        }
    }
    wait_drained();
    stop_consumer.store(true, std::memory_order_release);
    consumer.join();
    acc.emitted += recovery_acc.emitted;
    acc.dropped += recovery_acc.dropped;
    clio::log::install(nullptr);
    g_stop.store(true, std::memory_order_relaxed);
    if (timer.joinable())
    {
        timer.join();
    }

    std::uint64_t attempted = 0, delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        delivered += g_prod[p].delivered;
    }
    if (acc.emitted + acc.dropped != attempted)
    {
        fail("stalled-consumer emitted + dropped != attempted", acc.emitted + acc.dropped,
             attempted);
    }
    if (delivered != acc.emitted)
    {
        fail("stalled-consumer delivered != emitted", delivered, acc.emitted);
    }
    if (recovery_acc.dropped != 0)
    {
        fail("stalled-consumer post-stall recovery had drops", recovery_acc.dropped,
             recovery_acc.emitted);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("soak: workload=stalled-consumer seed=%" PRIu64
                " producers=%u ring=%u stalls=%" PRIu64 " elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, stalls.load(), elapsed);
    std::printf("soak: attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered=%" PRIu64 " max_emit_ns=%" PRIu64 "\n",
                attempted, acc.emitted, acc.dropped, delivered, max_emit_ns.load());
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

int run_multi_subsystem(std::uint64_t ops, double seconds, unsigned producers,
                        std::uint32_t ring_bytes)
{
    // 1. Logging ring + persistent logger.
    std::vector<std::uint32_t> ring_mem(ring_bytes / 4U);
    clio::buffer::mpsc_ring ring;
    if (ring.init(ring_mem.data(), ring_bytes, ring_bytes / 4U) != clio::status::ok)
    {
        std::fprintf(stderr, "bad --ring size for multi-subsystem\n");
        return 2;
    }
    const clio::clock_source host_clk = clio::profile::host::steady_clock_source(1);
    clio::log::logger log;
    (void)log.init(ring, &host_clk);
    log.set_priority_level(clio::level::error);
    clio::log::install(&log);

    // 2. Persistent NOR flash journal.
    nor_mem_storage flash(8, 1024, 8);
    clio::journal::journal jr(flash);
    std::vector<std::uint8_t> jr_scratch(256);
    clio::journal::config jr_cfg{};
    jr_cfg.journal_id = 0x50A40001U;
    jr_cfg.scratch = clio::mutable_bytes{jr_scratch.data(), jr_scratch.size()};
    if (jr.format(jr_cfg) != clio::status::ok)
    {
        fail("journal format failed");
        return 1;
    }

    // 3. Flight recorder (16 KiB data area).
    constexpr std::size_t k_fr_cap = 16384;
    std::vector<std::uint64_t> fr_backing((clio::flight_recorder::region_size(k_fr_cap) + 7U) / 8U,
                                          0);
    clio::mutable_bytes fr_region{reinterpret_cast<std::uint8_t*>(fr_backing.data()),
                                  clio::flight_recorder::region_size(k_fr_cap)};
    clio::flight_recorder::recorder fr;
    clio::flight_recorder::config fr_cfg{};
    fr_cfg.overflow = clio::flight_recorder::policy::overwrite_oldest;
    fr_cfg.boot_id = 1;
    fr_cfg.nonce = static_cast<std::uint32_t>(g_seed ^ (g_seed >> 32U));
    fr_cfg.clock = host_clk.domain;
    if (fr.format(fr_region, fr_cfg) != clio::status::ok)
    {
        fail("flight_recorder format failed");
        return 1;
    }

    // 4. Metrics registry (counter + gauge + histogram).
    clio::metrics::metric_slot m_slots[8]{};
    clio::metrics::registry mreg;
    if (mreg.init(m_slots, 8) != clio::status::ok)
    {
        fail("metrics registry init failed");
        return 1;
    }
    clio::metrics::counter m_ops{};
    clio::metrics::gauge m_inflight{};
    clio::metrics::histogram m_size{};
    static constexpr std::int64_t k_hist_bounds[4] = {16, 64, 256, 1024};
    std::atomic<clio::metrics::word> hist_buckets[5]{};
    {
        clio::metrics::metric_descriptor d1{};
        d1.name = "soak_ops";
        d1.module = "soak";
        d1.type = clio::metrics::metric_type::counter;
        if (mreg.add(d1, m_ops) != clio::status::ok)
        {
            fail("metrics add counter failed");
        }
        clio::metrics::metric_descriptor d2{};
        d2.name = "soak_active";
        d2.module = "soak";
        d2.type = clio::metrics::metric_type::gauge;
        if (mreg.add(d2, m_inflight) != clio::status::ok)
        {
            fail("metrics add gauge failed");
        }
        clio::metrics::metric_descriptor d3{};
        d3.name = "soak_size";
        d3.module = "soak";
        d3.type = clio::metrics::metric_type::histogram;
        d3.bounds = k_hist_bounds;
        d3.bound_count = 4;
        if (mreg.add(d3, m_size, hist_buckets, 5) != clio::status::ok)
        {
            fail("metrics add histogram failed");
        }
    }

    // 5. Profiler on consumer context.
    clio::profile::scope_entry prof_table[8]{};
    clio::profile::frame prof_stack[8]{};
    clio::profile::profiler prof;
    if (prof.init(prof_table, 8, prof_stack, 8, &host_clk) != clio::status::ok)
    {
        fail("profiler init failed");
        return 1;
    }

    // 6. Dispatcher + verify sink + flaky stream_sink (disconnect/reconnect fault injection).
    clio::sinks::dispatcher disp;
    clio::sinks::dispatcher_config dcfg{};
    dcfg.clock = &host_clk;
    dcfg.emit_loss_records = true;
    dcfg.loss_interval = 1'000'000ULL;
    dcfg.next_sequence = [](void* ctx) noexcept -> std::uint32_t
    { return static_cast<clio::log::logger*>(ctx)->next_sequence(); };
    dcfg.sequence_ctx = &log;
    if (disp.init(ring, dcfg) != clio::status::ok)
    {
        fail("dispatcher init failed");
        return 1;
    }

    multi_verify_sink vsink;
    vsink.jr = &jr;
    flaky_transport xport(g_seed ^ 0xA5A5A5A5ULL);
    clio::sinks::stream_sink ssink;
    std::vector<std::uint8_t> staging(4096);
    clio::sinks::stream_sink_config scfg{};
    scfg.transport_notifies = true;
    scfg.start_connected = true;
    scfg.resync_delimiter = true;
    if (ssink.init({&flaky_transport::write_cb, &flaky_transport::ready_cb, &xport}, staging.data(),
                   staging.size(), scfg) != clio::status::ok)
    {
        fail("stream_sink init failed");
        return 1;
    }
    if (disp.attach(vsink) != clio::status::ok || disp.attach(ssink) != clio::status::ok)
    {
        fail("dispatcher attach failed");
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::thread timer;
    if (seconds > 0)
    {
        timer = std::thread(
            [&]
            {
                while (!g_stop.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                            .count() >= seconds)
                    {
                        g_stop.store(true, std::memory_order_relaxed);
                    }
                }
            });
    }

    stats_accum acc{};
    std::atomic<bool> producers_done{false};
    std::uint64_t export_attempted = 0;

    std::thread consumer(
        [&]
        {
            std::uint64_t ticks = 0;
            while (!producers_done.load(std::memory_order_acquire))
            {
                (void)prof.enter(1, "consumer_drain", 1);
                const std::size_t n = disp.drain(64);
                disp.poll();
                (void)prof.exit();

                ++ticks;
                // Periodically inject sink disconnect -> reconnect + writable notifications.
                if ((ticks % 64U) == 16U && xport.connected)
                {
                    xport.connected = false;
                    ssink.notify_disconnected();
                }
                else if ((ticks % 64U) == 32U && !xport.connected)
                {
                    xport.connected = true;
                    ssink.notify_connected();
                    ssink.notify_writable();
                }
                else if (xport.connected)
                {
                    ssink.notify_writable();
                }

                // Periodically export metrics and profiler snapshots into the logger.
                if ((ticks % 128U) == 0U)
                {
                    const auto mr = clio::metrics::export_all(log, mreg);
                    export_attempted += mr.exported + mr.failed;
                    const auto pr = clio::profile::export_all(log, prof);
                    export_attempted += pr.exported + pr.failed;
                    acc.absorb(log.take_stats());
                }

                if (n == 0)
                {
                    std::this_thread::yield();
                }
            }
            // Ensure final reconnect, drain pending producer records, then emit final
            // metrics/profile snapshots and drain them cleanly.
            if (!xport.connected)
            {
                xport.connected = true;
                ssink.notify_connected();
                ssink.notify_writable();
            }
            while (disp.drain(64) > 0)
            {
                ssink.notify_writable();
                disp.poll();
            }
            const auto mr = clio::metrics::export_all(log, mreg);
            export_attempted += mr.exported + mr.failed;
            const auto pr = clio::profile::export_all(log, prof);
            export_attempted += pr.exported + pr.failed;
            while (disp.drain(64) > 0)
            {
                ssink.notify_writable();
                disp.poll();
            }
            for (int i = 0; i < 16; ++i)
            {
                ssink.notify_writable();
                if (disp.flush() == clio::status::ok)
                {
                    break;
                }
            }
            acc.absorb(log.take_stats());
        });

    std::vector<std::thread> threads;
    for (unsigned p = 0; p < producers; ++p)
    {
        const std::uint64_t quota = ops / producers + (p < ops % producers ? 1 : 0);
        threads.emplace_back(
            [&, p, quota]
            {
                rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL));
                auto& st = g_prod[p];
                const clio::detail::site info_site{3001, 1, CLIO_LEVEL_INFO, clio::wire::kind::log};
                const clio::detail::site err_site{3002, 1, CLIO_LEVEL_ERROR, clio::wire::kind::log};
                m_inflight.set(static_cast<std::int64_t>(p + 1U));
                for (std::uint64_t c = 1; c <= quota && !g_stop.load(std::memory_order_relaxed);
                     ++c)
                {
                    st.attempted.fetch_add(1, std::memory_order_relaxed);
                    const bool high = ((c & 63U) == 0U);
                    (void)log.emit(high ? err_site : info_site, p, c, check_word(p, c));
                    m_ops.inc();
                    m_size.record(static_cast<std::int64_t>(1U + (rng.next() & 511U)));
                    if ((c & 15U) == 0U)
                    {
                        // Append a deterministic tagged payload into the flight recorder.
                        std::uint64_t fr_rec[3] = {p, c, check_word(p, c)};
                        (void)fr.append(
                            clio::bytes_view{reinterpret_cast<const std::uint8_t*>(fr_rec),
                                             sizeof fr_rec},
                            high ? clio::level::error : clio::level::info);
                    }
                    if ((c & 31U) == 0U)
                    {
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                    }
                }
            });
    }
    for (auto& t : threads)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();
    clio::log::install(nullptr);
    g_stop.store(true, std::memory_order_relaxed);
    if (timer.joinable())
    {
        timer.join();
    }

    // Verify 1: Logger + Dispatcher exact accounting.
    std::uint64_t prod_attempted = 0, prod_delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        prod_attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        prod_delivered += g_prod[p].delivered;
    }
    const std::uint64_t total_attempted = prod_attempted + export_attempted;
    const auto ds = disp.stats();
    if (acc.emitted + acc.dropped != total_attempted)
    {
        fail("multi-subsystem emitted + dropped != attempted", acc.emitted + acc.dropped,
             total_attempted);
    }
    if (ds.drained != acc.emitted)
    {
        fail("multi-subsystem dispatcher drained != logger emitted", ds.drained, acc.emitted);
    }
    if (ds.corrupt != 0)
    {
        fail("multi-subsystem dispatcher saw corrupt records", ds.corrupt);
    }
    if (ring.corrupt())
    {
        fail("ring reported corruption");
    }

    // Verify 2: Metrics counter matches exact producer attempts and was exported.
    clio::metrics::metric_snapshot msnap{};
    if (mreg.snapshot(0, msnap) != clio::status::ok ||
        static_cast<std::uint64_t>(msnap.value) != prod_attempted)
    {
        fail("metrics counter mismatch", static_cast<std::uint64_t>(msnap.value), prod_attempted);
    }
    if (vsink.metric_records == 0)
    {
        fail("no metric records delivered");
    }

    // Verify 3: Profiler recorded calls and was exported.
    if (vsink.profile_records == 0)
    {
        fail("no profile records delivered");
    }

    // Verify 4: Flight recorder freeze, snapshot, parse_region, scan_records, payload check.
    fr.freeze(clio::flight_recorder::trigger_reason::manual, 0);
    std::vector<std::uint8_t> fr_snap(fr_region.size);
    std::size_t fr_snap_written = 0;
    if (fr.snapshot({fr_snap.data(), fr_snap.size()}, fr_snap_written) != clio::status::ok)
    {
        fail("flight_recorder snapshot failed");
    }
    clio::flight_recorder::region_info fr_info{};
    if (clio::flight_recorder::parse_region({fr_snap.data(), fr_snap_written}, fr_info) !=
        clio::status::ok)
    {
        fail("flight_recorder parse_region failed");
    }
    std::vector<clio::flight_recorder::record_ref> fr_refs(2048);
    clio::flight_recorder::scan_summary fr_sum{};
    if (clio::flight_recorder::scan_records({fr_snap.data(), fr_snap_written}, fr_info,
                                            fr_refs.data(), fr_refs.size(),
                                            fr_sum) != clio::status::ok)
    {
        fail("flight_recorder scan_records failed");
    }
    if (fr_sum.records == 0 || fr_sum.corrupt != 0)
    {
        fail("flight_recorder decode integrity", fr_sum.records, fr_sum.corrupt);
    }
    for (std::size_t i = 0; i < fr_sum.records; ++i)
    {
        const auto pl =
            clio::flight_recorder::record_payload({fr_snap.data(), fr_snap_written}, fr_refs[i]);
        if (pl.size != 24U)
        {
            fail("flight_recorder payload size", pl.size, 24U);
            break;
        }
        std::uint64_t vals[3]{};
        std::memcpy(vals, pl.data, sizeof vals);
        if (vals[2] != check_word(vals[0], vals[1]))
        {
            fail("flight_recorder payload check_word", vals[0], vals[1]);
            break;
        }
    }

    // Verify 5: Persistent flash journal sync + fresh remount + full enumeration integrity.
    if (jr.sync() != clio::status::ok)
    {
        fail("journal sync failed");
    }
    clio::journal::journal jr_remount(flash);
    if (jr_remount.mount(jr_cfg) != clio::status::ok)
    {
        fail("journal remount failed");
    }
    std::vector<std::uint8_t> jr_buf(jr_remount.max_payload());
    clio::journal::enumerate_summary jr_sum{};
    struct jr_check_ctx
    {
        std::uint64_t valid = 0;
    } jctx{};
    const auto jr_visit = [](void* ctx, const clio::journal::record_info&,
                             clio::bytes_view payload) noexcept -> bool
    {
        clio::wire::parsed_record pr{};
        if (clio::wire::parse_record(payload, pr) != clio::status::ok ||
            pr.h.k != clio::wire::kind::log)
        {
            fail("journal record parse failed", payload.size);
            return false;
        }
        ++static_cast<jr_check_ctx*>(ctx)->valid;
        return true;
    };
    if (jr_remount.for_each({jr_buf.data(), jr_buf.size()}, jr_visit, &jctx, &jr_sum) !=
        clio::status::ok)
    {
        fail("journal for_each failed");
    }
    if (jr_sum.gaps != 0 || jr_sum.incomplete != 0 || jctx.valid == 0 || flash.violations != 0)
    {
        fail("journal recovery integrity", jr_sum.gaps + jr_sum.incomplete + flash.violations,
             jctx.valid);
    }

    // Verify 6: stream_sink handled disconnects/reconnects and delivered framed records.
    const auto ss = ssink.stream_statistics();
    if (xport.frames_decoded == 0)
    {
        fail("stream_sink decoded 0 frames");
    }

    const double elapsed = std::max(
        1e-6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("soak: workload=multi-subsystem seed=%" PRIu64
                " producers=%u ring=%u elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, elapsed);
    std::printf("soak: log attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered_log=%" PRIu64 " metrics=%" PRIu64 " profile=%" PRIu64 "\n",
                total_attempted, acc.emitted, acc.dropped, prod_delivered, vsink.metric_records,
                vsink.profile_records);
    std::printf("soak: flight_recorder records=%zu corrupt=%zu | journal records=%" PRIu64
                " gaps=%zu nor_violations=%" PRIu64 "\n",
                fr_sum.records, fr_sum.corrupt, jctx.valid, jr_sum.gaps, flash.violations);
    std::printf("soak: stream_sink frames_decoded=%" PRIu64 " reconnects=%u bytes=%u\n",
                xport.frames_decoded, ss.reconnects, ss.bytes_written);
    const std::uint64_t f = g_failures.load();
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

std::uint64_t read_rss_kib() noexcept
{
    std::FILE* f = std::fopen("/proc/self/statm", "r");
    if (f == nullptr)
    {
        return 0;
    }
    unsigned long long size_pages = 0;
    unsigned long long rss_pages = 0;
    const int n = std::fscanf(f, "%llu %llu", &size_pages, &rss_pages);
    std::fclose(f);
    if (n != 2)
    {
        return 0;
    }
    return static_cast<std::uint64_t>(rss_pages) * 4U;
}

int run_mixed_endurance(std::uint64_t ops, double seconds, unsigned producers,
                        std::uint32_t ring_bytes)
{
    if (producers < 2U)
    {
        producers = 2U;
    }
    const std::uint32_t prio_reserve = std::max<std::uint32_t>(512U, ring_bytes / 4U);
    std::vector<std::uint8_t> mem(ring_bytes);
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(mem.data(), ring_bytes, prio_reserve)))
    {
        std::fprintf(stderr, "ring.init failed (ring=%u must be power of two >= 64)\n", ring_bytes);
        return 2;
    }

    clio::log::logger lg;
    if (!clio::ok(lg.init(ring)))
    {
        std::fprintf(stderr, "logger.init failed\n");
        return 2;
    }
    lg.set_priority_level(clio::level::error);
    clio::log::install(&lg);

    const auto t0 = std::chrono::steady_clock::now();
    const double target_seconds = seconds > 0 ? seconds : 15.0;

    std::atomic<bool> stop_consumer{false};
    std::atomic<bool> stall_consumer{false};
    std::atomic<std::uint64_t> drain_req{0};
    std::atomic<std::uint64_t> drain_ack{0};
    std::atomic<std::uint64_t> high_delivered{0};
    std::atomic<std::uint64_t> low_delivered{0};
    constexpr std::uint8_t k_err_lvl = static_cast<std::uint8_t>(clio::level::error);

    std::thread consumer(
        [&]
        {
            while (!stop_consumer.load(std::memory_order_acquire))
            {
                if (stall_consumer.load(std::memory_order_acquire))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                bool did_work = false;
                for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
                {
                    did_work = true;
                    clio::wire::parsed_record r{};
                    if (clio::wire::parse_record({v.data, v.size}, r) == clio::status::ok)
                    {
                        if (r.h.lvl >= k_err_lvl)
                        {
                            high_delivered.fetch_add(1, std::memory_order_relaxed);
                        }
                        else
                        {
                            low_delivered.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    verify(v.data, v.size);
                    ring.pop();
                }
                const std::uint64_t req = drain_req.load(std::memory_order_acquire);
                if (req > drain_ack.load(std::memory_order_relaxed) && ring.empty())
                {
                    drain_ack.store(req, std::memory_order_release);
                }
                if (!did_work)
                {
                    std::this_thread::yield();
                }
            }
            for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
            {
                clio::wire::parsed_record r{};
                if (clio::wire::parse_record({v.data, v.size}, r) == clio::status::ok)
                {
                    if (r.h.lvl >= k_err_lvl)
                    {
                        high_delivered.fetch_add(1, std::memory_order_relaxed);
                    }
                    else
                    {
                        low_delivered.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                verify(v.data, v.size);
                ring.pop();
            }
        });

    auto wait_drained = [&]
    {
        stall_consumer.store(false, std::memory_order_release);
        const std::uint64_t next = drain_req.load(std::memory_order_relaxed) + 1U;
        drain_req.store(next, std::memory_order_release);
        while (drain_ack.load(std::memory_order_acquire) < next)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    };

    std::uint64_t next_c[k_max_producers];
    for (auto& c : next_c)
    {
        c = 1;
    }

    stats_accum total_acc{};
    stats_accum loss_free_acc{};
    stats_accum burst_acc{};
    stats_accum recovery_acc{};
    stats_accum stall_acc{};
    stats_accum overload_acc{};
    std::uint64_t high_attempted = 0;
    std::uint64_t aborts_verified = 0;
    std::uint64_t cycles = 0;
    std::uint64_t rss_min_kib = read_rss_kib();
    std::uint64_t rss_max_kib = rss_min_kib;
    double last_report_sec = 0.0;

    auto elapsed_sec = [&]() noexcept -> double
    { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

    while (elapsed_sec() < target_seconds &&
           (seconds > 0 || cycles < std::max<std::uint64_t>(1, ops / 50000)))
    {
        ++cycles;

        // Phase 1: Realistic loss-free logging (paced 2 producers, 0 drops expected).
        {
            const unsigned lf_prods = std::min(producers, 2U);
            constexpr std::uint64_t k_lf_each = 256;
            std::vector<std::thread> th;
            for (unsigned p = 0; p < lf_prods; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_lf_each;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 1U} * 0x9E3779B97F4A7C15ULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_lf_each; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                            if ((c & 15U) == 0U)
                            {
                                std::this_thread::sleep_for(std::chrono::microseconds(25));
                            }
                        }
                    });
            }
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            const auto d = lg.take_stats();
            loss_free_acc.absorb(d);
            total_acc.absorb(d);
            if (d.dropped != 0)
            {
                fail("mixed-endurance loss-free phase dropped records", d.dropped, 0);
            }
        }

        // Phase 2: Bursty logging exceeding ring, followed by drain & loss-free recovery.
        {
            constexpr std::uint64_t k_burst_each = 25'000;
            std::vector<std::thread> th;
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_burst_each;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 11U} * 0xBF58476D1CE4E5B9ULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_burst_each; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                        }
                    });
            }
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            const auto d_burst = lg.take_stats();
            burst_acc.absorb(d_burst);
            total_acc.absorb(d_burst);

            // Recovery burst: paced, must experience 0 drops.
            constexpr std::uint64_t k_rec_each = 32;
            th.clear();
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_rec_each;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 23U} * 0x94D049BB133111EBULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_rec_each; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                            std::this_thread::sleep_for(std::chrono::microseconds(20));
                        }
                    });
            }
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            const auto d_rec = lg.take_stats();
            recovery_acc.absorb(d_rec);
            total_acc.absorb(d_rec);
            if (d_rec.dropped != 0)
            {
                fail("mixed-endurance burst recovery dropped records", d_rec.dropped, 0);
            }
        }

        // Phase 3: Mixed-priority logging (producer 0 = CRITICAL, others = INFO).
        {
            constexpr std::uint64_t k_high_n = 64;
            constexpr std::uint64_t k_low_n = 25'000;
            std::vector<std::thread> th;
            const std::uint64_t h_first = next_c[0];
            next_c[0] += k_high_n;
            high_attempted += k_high_n;
            th.emplace_back(
                [h_first]
                {
                    auto& st = g_prod[0];
                    for (std::uint64_t c = h_first; c < h_first + k_high_n; ++c)
                    {
                        st.attempted.fetch_add(1, std::memory_order_relaxed);
                        CLIO_LOG_M(soak, CRITICAL, "p={} c={} k={}", 0U, c, check_word(0U, c));
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                    }
                });
            for (unsigned p = 1; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_low_n;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 37U} * 0x9E3779B97F4A7C15ULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_low_n; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                        }
                    });
            }
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            total_acc.absorb(lg.take_stats());
        }

        // Phase 4: Consumer stall + recovery.
        {
            stall_consumer.store(true, std::memory_order_release);
            constexpr std::uint64_t k_stall_each = 10'000;
            std::vector<std::thread> th;
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_stall_each;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 53U} * 0xBF58476D1CE4E5B9ULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_stall_each; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                        }
                    });
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            stall_consumer.store(false, std::memory_order_release);
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            const auto d_stall = lg.take_stats();
            stall_acc.absorb(d_stall);
            total_acc.absorb(d_stall);
        }

        // Phase 5: Controlled overload + reservation lifecycle (reserve/abort) verification.
        {
            constexpr std::uint64_t k_ov_each = 40'000;
            std::vector<std::thread> th;
            for (unsigned p = 0; p < producers; ++p)
            {
                const std::uint64_t first = next_c[p];
                next_c[p] += k_ov_each;
                th.emplace_back(
                    [p, first, cycles]
                    {
                        rng64 rng(g_seed ^ (std::uint64_t{p + 71U} * 0x94D049BB133111EBULL) ^
                                  cycles);
                        auto& st = g_prod[p];
                        for (std::uint64_t c = first; c < first + k_ov_each; ++c)
                        {
                            st.attempted.fetch_add(1, std::memory_order_relaxed);
                            emit_sample_record(p, c, rng);
                        }
                    });
            }
            for (auto& t : th)
            {
                t.join();
            }
            wait_drained();
            const auto d_ov = lg.take_stats();
            overload_acc.absorb(d_ov);
            total_acc.absorb(d_ov);

            // Explicit reservation lifecycle check: reserve -> abort -> double-abort rejected.
            auto res = ring.reserve(32U);
            if (res)
            {
                if (ring.abort(res) != clio::status::ok)
                {
                    fail("mixed-endurance reservation abort failed");
                }
                if (ring.abort(res) != clio::status::invalid_argument)
                {
                    fail("mixed-endurance double abort was not rejected");
                }
                ++aborts_verified;
            }
            wait_drained();
        }

        const std::uint64_t rss = read_rss_kib();
        if (rss > 0)
        {
            if (rss_min_kib == 0 || rss < rss_min_kib)
            {
                rss_min_kib = rss;
            }
            if (rss > rss_max_kib)
            {
                rss_max_kib = rss;
            }
        }

        const double now_s = elapsed_sec();
        if (now_s - last_report_sec >= 600.0)
        {
            last_report_sec = now_s;
            std::printf("endurance-progress: elapsed=%.1fs cycles=%" PRIu64 " emitted=%" PRIu64
                        " dropped=%" PRIu64 " rss_kib=%" PRIu64 " failures=%" PRIu64 "\n",
                        now_s, cycles, total_acc.emitted, total_acc.dropped, rss,
                        g_failures.load());
            std::fflush(stdout);
        }
    }

    // Final loss-free recovery verification burst on the exact same persistent logger.
    {
        constexpr std::uint64_t k_final_each = 64;
        for (unsigned p = 0; p < producers; ++p)
        {
            const std::uint64_t first = next_c[p];
            next_c[p] += k_final_each;
            rng64 rng(g_seed ^ 0xF1A11234ULL ^ p);
            auto& st = g_prod[p];
            for (std::uint64_t c = first; c < first + k_final_each; ++c)
            {
                st.attempted.fetch_add(1, std::memory_order_relaxed);
                emit_sample_record(p, c, rng);
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        }
        wait_drained();
        const auto d_final = lg.take_stats();
        recovery_acc.absorb(d_final);
        total_acc.absorb(d_final);
        if (d_final.dropped != 0)
        {
            fail("mixed-endurance final recovery burst dropped records", d_final.dropped, 0);
        }
    }

    stop_consumer.store(true, std::memory_order_release);
    consumer.join();
    total_acc.absorb(lg.take_stats());
    clio::log::install(nullptr);

    std::uint64_t total_attempted = 0;
    std::uint64_t total_delivered = 0;
    for (unsigned p = 0; p < producers; ++p)
    {
        total_attempted += g_prod[p].attempted.load(std::memory_order_relaxed);
        total_delivered += g_prod[p].delivered;
    }

    if (total_attempted != total_acc.emitted + total_acc.dropped)
    {
        fail("mixed-endurance attempted != emitted + dropped", total_attempted,
             total_acc.emitted + total_acc.dropped);
    }
    if (total_delivered != total_acc.emitted)
    {
        fail("mixed-endurance delivered != emitted", total_delivered, total_acc.emitted);
    }
    if (ring.corrupt())
    {
        fail("mixed-endurance ring reported corrupt");
    }

    const std::uint64_t h_del = high_delivered.load(std::memory_order_relaxed);
    const double h_surv =
        high_attempted > 0
            ? (100.0 * static_cast<double>(h_del) / static_cast<double>(high_attempted))
            : 100.0;
    const double elapsed = std::max(1e-6, elapsed_sec());
    const std::uint64_t f = g_failures.load();

    std::printf("soak: workload=mixed-endurance seed=%" PRIu64
                " producers=%u ring=%u reserve=%u cycles=%" PRIu64 " elapsed=%.2fs\n",
                g_seed, producers, ring_bytes, prio_reserve, cycles, elapsed);
    std::printf("soak: attempted=%" PRIu64 " accepted=%" PRIu64 " dropped=%" PRIu64
                " delivered=%" PRIu64 " (%.2f Mops/s)\n",
                total_attempted, total_acc.emitted, total_acc.dropped, total_delivered,
                static_cast<double>(total_attempted) / (elapsed * 1e6));
    std::printf("soak: phases loss_free=%" PRIu64 "/0drop burst=%" PRIu64 "acc/%" PRIu64
                "drop recovery=%" PRIu64 "/0drop stall=%" PRIu64 "acc/%" PRIu64
                "drop overload=%" PRIu64 "acc/%" PRIu64 "drop\n",
                loss_free_acc.emitted, burst_acc.emitted, burst_acc.dropped, recovery_acc.emitted,
                stall_acc.emitted, stall_acc.dropped, overload_acc.emitted, overload_acc.dropped);
    std::printf("soak: high_prio attempted=%" PRIu64 " delivered=%" PRIu64
                " (%.2f%% survival) | aborts_verified=%" PRIu64 " | rss_kib min=%" PRIu64
                " max=%" PRIu64 " | ring_corrupt=%d\n",
                high_attempted, h_del, h_surv, aborts_verified, rss_min_kib, rss_max_kib,
                ring.corrupt() ? 1 : 0);
    std::printf("soak: %s (%" PRIu64 " integrity failures)\n", f ? "FAIL" : "PASS", f);
    return f ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    std::uint64_t ops = 10'000'000;
    double seconds = 0;
    unsigned producers = 4;
    std::uint32_t ring_bytes = 1U << 16U;
    workload_kind workload = workload_kind::overload;
    g_seed = k_default_seed;
    reset_globals();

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
        else if (!std::strcmp(argv[i], "--seed"))
            g_seed = std::strtoull(argv[i + 1], nullptr, 0);
        else if (!std::strcmp(argv[i], "--workload"))
        {
            if (!parse_workload(argv[i + 1], workload))
            {
                std::fprintf(
                    stderr,
                    "unknown --workload '%s' (expected: overload, loss-free, bursty, "
                    "mixed-priority, stalled-consumer, multi-subsystem, mixed-endurance)\n",
                    argv[i + 1]);
                return 2;
            }
        }
        else
        {
            std::fprintf(stderr, "unknown option '%s'\n", argv[i]);
            return 2;
        }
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

    (void)workload_name(workload);
    switch (workload)
    {
        case workload_kind::overload: return run_overload(ops, seconds, producers, ring_bytes);
        case workload_kind::loss_free: return run_loss_free(ops, seconds, producers, ring_bytes);
        case workload_kind::bursty: return run_bursty(ops, seconds, producers, ring_bytes);
        case workload_kind::mixed_priority:
            return run_mixed_priority(ops, seconds, producers, ring_bytes);
        case workload_kind::stalled_consumer:
            return run_stalled_consumer(ops, seconds, producers, ring_bytes);
        case workload_kind::multi_subsystem:
            return run_multi_subsystem(ops, seconds, producers, ring_bytes);
        case workload_kind::mixed_endurance:
            return run_mixed_endurance(ops, seconds, producers, ring_bytes);
    }
    return 2;
}
