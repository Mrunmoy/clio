// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/adapters/posix_socket.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/basic_sinks.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <vector>

using namespace clio;

namespace
{
int listen_on(int type, std::uint16_t& port)
{
    const int fd = ::socket(AF_INET, type | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a), 0);
    socklen_t len = sizeof a;
    EXPECT_EQ(::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len), 0);
    port = ntohs(a.sin_port);
    if (type == SOCK_STREAM)
    {
        EXPECT_EQ(::listen(fd, 4), 0);
    }
    return fd;
}

std::vector<std::vector<std::uint8_t>> unframe_all(const std::vector<std::uint8_t>& bytes)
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
        std::uint8_t rec[512];
        status st = status::ok;
        const std::size_t n = wire::unframe_record({cur.data(), cur.size()}, rec, sizeof rec, st);
        if (n != 0)
        {
            out.emplace_back(rec, rec + n);
        }
        cur.clear();
    }
    return out;
}

struct Rig
{
    alignas(8) std::uint8_t mem[4096]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    detail::site site{0x55, 9, 2, wire::kind::log};
    Rig()
    {
        EXPECT_EQ(ring.init(mem, sizeof mem), status::ok);
        EXPECT_EQ(lg.init(ring), status::ok);
    }
    std::vector<std::uint8_t> feed(sinks::sink& s, unsigned v)
    {
        EXPECT_EQ(lg.emit(site, v, "socket test payload"), status::ok);
        auto view = ring.peek();
        wire::parsed_record p{};
        EXPECT_EQ(wire::parse_record({view.data, view.size}, p), status::ok);
        std::vector<std::uint8_t> raw(view.data, view.data + view.size);
        (void)s.offer(p, {view.data, view.size});
        ring.pop();
        return raw;
    }
};
} // namespace

TEST(PosixUdp, SendsOneFramePerDatagram)
{
    std::uint16_t port = 0;
    const int rx = listen_on(SOCK_DGRAM, port);
    adapters::udp_socket udp;
    ASSERT_EQ(udp.open("127.0.0.1", port), status::ok);
    std::uint8_t staging[2048];
    sinks::stream_sink s;
    sinks::stream_sink_config cfg;
    cfg.datagram = true;
    ASSERT_EQ(s.init(udp.transport(), staging, sizeof staging, cfg), status::ok);
    Rig rig;
    std::vector<std::vector<std::uint8_t>> sent;
    for (unsigned i = 0; i < 10; ++i)
    {
        sent.push_back(rig.feed(s, i));
    }
    EXPECT_EQ(s.flush(), status::ok);
    for (unsigned i = 0; i < 10; ++i)
    {
        std::uint8_t buf[1024];
        const ssize_t n = ::recv(rx, buf, sizeof buf, 0);
        ASSERT_GT(n, 0);
        auto got = unframe_all(std::vector<std::uint8_t>(buf, buf + n));
        ASSERT_EQ(got.size(), 1U);
        EXPECT_EQ(got[0], sent[i]);
    }
    ::close(rx);
    EXPECT_EQ(udp.open("not-an-ip", port), status::invalid_argument);
}

TEST(PosixUdp, ClosedSocketReportsFailureWithoutWedgingOrCountingBytes)
{
    adapters::udp_socket udp; // m_fd < 0
    std::uint8_t staging[2048];
    sinks::stream_sink s;
    sinks::stream_sink_config cfg;
    cfg.datagram = true;
    cfg.transport_notifies = false;
    ASSERT_EQ(s.init(udp.transport(), staging, sizeof staging, cfg), status::ok);
    Rig rig;
    for (unsigned i = 0; i < 4; ++i)
    {
        (void)rig.feed(s, i);
    }
    EXPECT_EQ(s.flush(), status::ok);
    EXPECT_EQ(udp.stats().errors, 4U);
    EXPECT_EQ(s.stats().failed, 4U);
    EXPECT_EQ(s.stream_statistics().bytes_written, 0U);
}

TEST(PosixTcp, DeliversAcrossBackpressureDisconnectAndReconnect)
{
    std::uint16_t port = 0;
    const int lfd = listen_on(SOCK_STREAM, port);
    std::uint8_t staging[1 << 16];
    sinks::stream_sink s;
    sinks::stream_sink_config cfg;
    cfg.start_connected = false;
    ASSERT_EQ(s.init({}, staging, sizeof staging, cfg), status::invalid_argument);
    adapters::tcp_socket tcp;
    ASSERT_EQ(s.init(tcp.transport(), staging, sizeof staging, cfg), status::ok);
    tcp.attach(&s);
    ASSERT_EQ(tcp.connect("127.0.0.1", port, 1000), status::ok);
    int c1 = ::accept(lfd, nullptr, nullptr);
    ASSERT_GE(c1, 0);
    // Tiny receive buffer so backpressure actually happens.
    Rig rig;
    std::vector<std::vector<std::uint8_t>> sent;
    for (unsigned i = 0; i < 2000; ++i)
    {
        sent.push_back(rig.feed(s, i));
    }
    std::vector<std::uint8_t> got_bytes;
    for (int spins = 0; spins < 10000 && s.flush() != status::ok; ++spins)
    {
        std::uint8_t buf[4096];
        const ssize_t n = ::recv(c1, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0)
        {
            got_bytes.insert(got_bytes.end(), buf, buf + n);
        }
        tcp.service(1);
    }
    ASSERT_EQ(s.flush(), status::ok);
    for (;;)
    {
        std::uint8_t buf[4096];
        const ssize_t n = ::recv(c1, buf, sizeof buf, MSG_DONTWAIT);
        if (n <= 0)
        {
            break;
        }
        got_bytes.insert(got_bytes.end(), buf, buf + n);
    }
    const auto st = s.stats();
    auto got = unframe_all(got_bytes);
    EXPECT_EQ(got.size() + st.dropped, sent.size());
    EXPECT_GT(got.size(), 0U);

    // Peer closes: the next writes fail, the sink is told, records stage; reconnect resumes.
    ::close(c1);
    ::usleep(20000);
    for (unsigned i = 0; i < 50 && s.state() != sinks::link_state::disconnected; ++i)
    {
        rig.feed(s, 9000 + i);
        ::usleep(1000);
    }
    EXPECT_EQ(s.state(), sinks::link_state::disconnected);
    EXPECT_GE(tcp.stats().disconnects, 1U);
    auto last = rig.feed(s, 12345);
    ASSERT_EQ(tcp.reconnect(1000), status::ok);
    int c2 = ::accept(lfd, nullptr, nullptr);
    ASSERT_GE(c2, 0);
    EXPECT_EQ(s.flush(), status::ok);
    std::vector<std::uint8_t> after;
    pollfd p{c2, POLLIN, 0};
    while (::poll(&p, 1, 200) == 1)
    {
        std::uint8_t buf[4096];
        const ssize_t n = ::recv(c2, buf, sizeof buf, 0);
        if (n <= 0)
        {
            break;
        }
        after.insert(after.end(), buf, buf + n);
    }
    auto got2 = unframe_all(after);
    ASSERT_FALSE(got2.empty());
    EXPECT_EQ(got2.back(), last);
    ::close(c2);
    ::close(lfd);
}

TEST(PosixFd, TextWriterWritesWholeLine)
{
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    EXPECT_EQ(adapters::fd_text_write(&fds[1], "hello\n", 6), status::ok);
    char buf[16];
    EXPECT_EQ(::read(fds[0], buf, sizeof buf), 6);
    ::close(fds[0]);
    ::close(fds[1]);
}
