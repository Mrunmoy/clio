// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARMv6-M (Cortex-M0, QEMU "microbit" / nRF51) logging integrity test.
//
// Two producers share one mpsc_ring through the real logger and macros: the main loop and the
// SysTick interrupt, which preempts the main loop at arbitrary points, including inside the
// ring's compare-and-swap (provided by clio_armv6m_atomics on this architecture). A consumer
// in the main loop drains and verifies every record: parse, check word, per-producer order,
// and exact accounting (attempted == emitted + dropped, delivered == emitted).

#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"

#include <cstdint>

#include "semihost.hpp"

namespace
{
// nRF51 UART (QEMU nrf51_uart): ENABLE, STARTTX, TXD.
volatile std::uint32_t& reg(std::uint32_t a)
{
    return *reinterpret_cast<volatile std::uint32_t*>(a);
}
void uart_init()
{
    reg(0x40002500U) = 4U; // ENABLE
    reg(0x40002008U) = 1U; // TASKS_STARTTX
}
void putc_(char c)
{
    reg(0x4000251CU) = static_cast<std::uint8_t>(c); // TXD
}
void puts_(const char* s)
{
    while (*s != '\0')
    {
        putc_(*s++);
    }
}
void putu(std::uint32_t v)
{
    char b[11];
    int n = 0;
    do
    {
        b[n++] = static_cast<char>('0' + v % 10U);
        v /= 10U;
    } while (v != 0U);
    while (n > 0)
    {
        putc_(b[--n]);
    }
}

std::uint32_t check_word(std::uint32_t p, std::uint32_t c)
{
    std::uint32_t x = (p << 28U) ^ c ^ 0x9E3779B9U;
    x ^= x >> 16U;
    x *= 0x7FEB352DU;
    return x ^ (x >> 15U);
}

alignas(4) std::uint8_t g_ring_mem[2048];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_log;

volatile std::uint32_t g_attempted[2];
std::uint32_t g_delivered[2];
std::uint32_t g_last[2];
std::uint32_t g_failures;
volatile std::uint32_t g_isr_counter;
volatile bool g_isr_enabled;

constexpr std::uint32_t k_main_records = 20000;
constexpr std::uint32_t k_isr_records = 5000;

void produce(std::uint32_t p, std::uint32_t c)
{
    g_attempted[p] = g_attempted[p] + 1U;
    CLIO_INFO("p={} c={} k={}", p, c, check_word(p, c));
}

bool read_u(clio::wire::reader& r, std::uint64_t& v)
{
    std::uint8_t t = 0;
    return r.u8(t) && t == static_cast<std::uint8_t>(clio::wire::tag::uint) && r.uleb(v);
}

void consume()
{
    for (;;)
    {
        const auto v = g_ring.peek();
        if (v.data == nullptr)
        {
            return;
        }
        clio::wire::parsed_record pr{};
        std::uint64_t p = 0, c = 0, k = 0;
        if (clio::wire::parse_record({v.data, v.size}, pr) != clio::status::ok)
        {
            ++g_failures;
        }
        else
        {
            clio::wire::reader r(pr.args.data, pr.args.size);
            if (!read_u(r, p) || !read_u(r, c) || !read_u(r, k) || p > 1U ||
                k != check_word(static_cast<std::uint32_t>(p), static_cast<std::uint32_t>(c)) ||
                c <= g_last[p])
            {
                ++g_failures;
            }
            else
            {
                g_last[p] = static_cast<std::uint32_t>(c);
                ++g_delivered[p];
            }
        }
        g_ring.pop();
    }
}
} // namespace

extern "C" void systick_handler()
{
    if (g_isr_enabled && g_isr_counter < k_isr_records)
    {
        g_isr_counter = g_isr_counter + 1U;
        produce(1U, g_isr_counter);
    }
}

extern "C" [[noreturn]] void app_main()
{
    uart_init();
    puts_("ARMV6M begin\n");
    if (g_ring.init(g_ring_mem, sizeof g_ring_mem) != clio::status::ok)
    {
        semihost_exit(2);
    }
    (void)g_log.init(g_ring);
    clio::log::install(&g_log);

    // SysTick from the core clock, short period so it lands inside producer code paths.
    reg(0xE000E014U) = 1500U; // RVR
    reg(0xE000E018U) = 0U;    // CVR
    reg(0xE000E010U) = 7U;    // CLKSOURCE | TICKINT | ENABLE
    g_isr_enabled = true;

    for (std::uint32_t c = 1; c <= k_main_records; ++c)
    {
        produce(0U, c);
        if ((c & 63U) == 0U) // drain rarely so the ring also overflows
        {
            consume();
        }
    }
    const std::uint32_t isr_during_main = g_isr_counter;
    // Let the interrupt producer finish (bounded wait), then drain.
    for (std::uint32_t spin = 0; g_isr_counter < k_isr_records && spin < 50000000U; ++spin)
    {
        consume();
    }
    reg(0xE000E010U) = 0U;
    consume();

    const auto ls = g_log.stats();
    const std::uint32_t attempted = g_attempted[0] + g_attempted[1];
    const std::uint32_t delivered = g_delivered[0] + g_delivered[1];
    puts_("ARMV6M attempted=");
    putu(attempted);
    puts_(" isr=");
    putu(g_attempted[1]);
    puts_(" isr_during_main=");
    putu(isr_during_main);
    puts_(" emitted=");
    putu(ls.emitted);
    puts_(" dropped=");
    putu(ls.dropped);
    puts_(" delivered=");
    putu(delivered);
    puts_(" failures=");
    putu(g_failures);
    putc_('\n');
    const bool ok = g_failures == 0U && ls.emitted + ls.dropped == attempted &&
                    delivered == ls.emitted && g_attempted[1] == k_isr_records &&
                    isr_during_main > 100U && ls.dropped > 0U && !g_ring.corrupt();
    puts_(ok ? "ARMV6M PASS\n" : "ARMV6M FAIL\n");
    semihost_exit(ok ? 0U : 1U);
}
