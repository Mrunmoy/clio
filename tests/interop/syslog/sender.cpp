// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Sends RFC 5424 messages produced by Clio to a syslog receiver over UDP (RFC 5426) and TCP with
// octet counting (RFC 6587 section 3.4.1), and records every byte it sent so run.sh can compare
// what the receiver parsed with what was sent.
//
// Usage: clio_syslog_interop_sender <udp-port> <tcp-port> <output-dir>
// Writes <output-dir>/sent_udp.bin and sent_tcp.bin, both as octet-counted frames.

#include "clio/adapters/posix_socket.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/syslog/syslog_sink.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

using namespace clio;

namespace
{
std::uint64_t realtime_ns(void*) noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

std::uint64_t monotonic_ms(void*) noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ULL;
}

// Records what actually went out: for datagrams each accepted datagram, for streams the bytes.
struct tee
{
    sinks::transport inner;
    std::FILE* log;
    bool datagram;

    static std::size_t write(void* c, const std::uint8_t* d, std::size_t n) noexcept
    {
        auto* self = static_cast<tee*>(c);
        const std::size_t k = self->inner.write(self->inner.ctx, d, n);
        if (self->datagram)
        {
            if (k == n)
            {
                std::fprintf(self->log, "%zu ", n);
                std::fwrite(d, 1, n, self->log);
            }
        }
        else
        {
            std::fwrite(d, 1, k, self->log);
        }
        return k;
    }
    sinks::transport transport()
    {
        return {&tee::write, nullptr, this};
    }
};

int fail(const char* what)
{
    std::fprintf(stderr, "sender: %s\n", what);
    return 2;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4)
    {
        return fail("usage: sender <udp-port> <tcp-port> <output-dir>");
    }
    const auto udp_port = static_cast<std::uint16_t>(std::atoi(argv[1]));
    const auto tcp_port = static_cast<std::uint16_t>(std::atoi(argv[2]));
    const std::string dir = argv[3];
    std::FILE* udp_log = std::fopen((dir + "/sent_udp.bin").c_str(), "wb");
    std::FILE* tcp_log = std::fopen((dir + "/sent_tcp.bin").c_str(), "wb");
    if (udp_log == nullptr || tcp_log == nullptr)
    {
        return fail("cannot open output files");
    }

    static const clock_domain domains[2] = {
        {1, clock_kind::realtime_unix, sync_state::unsynchronised, 64, 1000000000, 0xFFFFFFFFU},
        {2, clock_kind::monotonic, sync_state::unknown, 64, 1000, 0xFFFFFFFFU}};
    const clock_source rt{&realtime_ns, nullptr, domains[0]};
    const clock_source mono{&monotonic_ms, nullptr, domains[1]};

    alignas(8) static std::uint8_t ring_mem[1 << 15];
    buffer::mpsc_ring ring;
    log::logger lg;
    log::logger lg_mono;
    if (ring.init(ring_mem, sizeof ring_mem) != status::ok || lg.init(ring, &rt) != status::ok ||
        lg_mono.init(ring, &mono) != status::ok)
    {
        return fail("ring/logger init");
    }
    log::install(&lg);

    adapters::udp_socket udp;
    adapters::tcp_socket tcp;
    if (udp.open("127.0.0.1", udp_port) != status::ok)
    {
        return fail("udp open");
    }
    tee udp_tee{udp.transport(), udp_log, true};
    tee tcp_tee{tcp.transport(), tcp_log, false};

    syslog::syslog_config base;
    base.fac = syslog::facility::local3;
    base.hostname = "clio-dev.example.com";
    base.app_name = "clio_interop";
    base.procid = "4242";
    base.domains = domains;
    base.domain_count = 2;
    base.clio_sd_id = "clio@32473";

    static std::uint8_t udp_staging[16384];
    static std::uint8_t tcp_staging[16384];
    static char udp_scratch[syslog::syslog_sink::scratch_size(2048)];
    static char tcp_scratch[syslog::syslog_sink::scratch_size(2048)];
    syslog::syslog_sink udp_sink;
    syslog::syslog_sink tcp_sink;
    syslog::syslog_config ucfg = base;
    ucfg.mode = syslog::transport_mode::udp;
    ucfg.max_message = 2048;
    syslog::syslog_config tcfg = base;
    tcfg.mode = syslog::transport_mode::tcp_octet_counted;
    tcfg.utf8_bom = true;
    sinks::stream_sink_config tcp_stream;
    tcp_stream.start_connected = false;
    if (udp_sink.init(udp_tee.transport(), udp_staging, sizeof udp_staging, udp_scratch,
                      sizeof udp_scratch, ucfg) != status::ok ||
        tcp_sink.init(tcp_tee.transport(), tcp_staging, sizeof tcp_staging, tcp_scratch,
                      sizeof tcp_scratch, tcfg, tcp_stream) != status::ok)
    {
        return fail("sink init");
    }
    udp_sink.set_min_level(level::debug);
    tcp_sink.set_min_level(level::debug);
    tcp.attach(&tcp_sink);
    if (tcp.connect("127.0.0.1", tcp_port, 2000) != status::ok)
    {
        return fail("tcp connect");
    }

    sinks::dispatcher disp;
    sinks::dispatcher_config dc;
    dc.emit_loss_records = false;
    if (disp.init(ring, dc) != status::ok || disp.attach(udp_sink) != status::ok ||
        disp.attach(tcp_sink) != status::ok)
    {
        return fail("dispatcher");
    }

    unsigned id = 0;
    CLIO_LOG_M(storage, DEBUG, "interop id={} debug value {}", ++id, 17U);
    CLIO_LOG_M(storage, INFO, "interop id={} info {} {}", ++id, -5, true);
    CLIO_LOG_M(storage, NOTICE, "interop id={} notice float {}", ++id, 2.5);
    CLIO_LOG_M(storage, WARNING, "interop id={} warning str {}", ++id, "with \"quotes\" and ]");
    CLIO_LOG_M(storage, ERROR, "interop id={} error code {:x}", ++id, 0xBEEFU);
    CLIO_LOG_M(storage, CRITICAL, "interop id={} critical", ++id);
    CLIO_LOG_M(storage, ALERT, "interop id={} alert", ++id);
    CLIO_LOG_M(storage, EMERGENCY, "interop id={} emergency", ++id);
    char text[96];
    std::snprintf(text, sizeof text,
                  "interop id=%u text: backslash \\ bracket ] brace { utf8 \xC2\xB0"
                  "C",
                  ++id);
    (void)lg.emit_text(module_id("interop"), level::notice, 0, text);
    std::snprintf(text, sizeof text, "interop id=%u monotonic clock, NILVALUE timestamp", ++id);
    (void)lg_mono.emit_text(module_id("interop"), level::info, 0, text);
    unsigned event_blocks = 3;
    CLIO_EVENT_M(storage, interop_event, event_blocks);
    ++id;

    for (int i = 0; i < 100 && disp.drain(64) != 0; ++i)
    {
    }
    // Everything staged must be on the wire before raw frames share the TCP connection.
    int spins = 0;
    while (disp.flush() != status::ok && spins++ < 2000)
    {
        tcp.service(5);
    }
    if (disp.flush() != status::ok)
    {
        return fail("flush timed out");
    }
    // Hand-built messages exercise SD escaping and facilities beyond what records produce.
    const syslog::sd_param params[] = {{"quote", "a\"b"},
                                       {"backslash", "c\\d"},
                                       {"bracket", "e]f"},
                                       {"utf8", "\xC3\xA9t\xC3\xA9"}};
    const syslog::sd_element sd[] = {{"escapes@32473", params, 4}};
    for (unsigned f = 0; f < 24; f += 7)
    {
        syslog::message m;
        m.fac = static_cast<syslog::facility>(f);
        m.severity = static_cast<std::uint8_t>(f % 8);
        m.ts = syslog::timestamp_from_ticks(realtime_ns(nullptr), domains[0]);
        m.ts.frac_digits = 3;
        m.hostname = "192.0.2.1";
        m.app_name = "handmade";
        m.msgid = "ID47";
        m.sd = sd;
        m.sd_count = 1;
        std::snprintf(text, sizeof text, "interop id=%u hand-built facility %u", ++id, f);
        m.msg = text;
        char buf[1024];
        std::size_t len = 0;
        if (syslog::format(m, buf, sizeof buf, len) != status::ok)
        {
            return fail("format");
        }
        if (tee::write(&udp_tee, reinterpret_cast<const std::uint8_t*>(buf), len) != len)
        {
            return fail("udp write");
        }
        char frame[1100];
        std::size_t flen = 0;
        if (syslog::frame_octet_counted({buf, len}, frame, sizeof frame, flen) != status::ok)
        {
            return fail("frame");
        }
        std::size_t off = 0;
        for (int tries = 0; off < flen && tries < 1000; ++tries)
        {
            off += tee::write(&tcp_tee, reinterpret_cast<const std::uint8_t*>(frame) + off,
                              flen - off);
            if (off < flen)
            {
                tcp.service(5);
            }
        }
        if (off != flen)
        {
            return fail("tcp write");
        }
    }
    const auto us = udp_sink.stats();
    const auto ts = tcp_sink.stats();
    std::fprintf(stderr,
                 "sender: %u messages per transport; udp accepted=%u dropped=%u failed=%u; "
                 "tcp accepted=%u dropped=%u failed=%u\n",
                 id, us.accepted, us.dropped, us.failed, ts.accepted, ts.dropped, ts.failed);
    std::fclose(udp_log);
    std::fclose(tcp_log);
    tcp.close();
    log::install(nullptr);
    return (us.dropped + us.failed + ts.dropped + ts.failed) == 0 ? 0 : 1;
}
