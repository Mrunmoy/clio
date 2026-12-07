// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/adapters/posix_socket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace clio::adapters
{

namespace
{
bool make_addr(const char* ipv4, std::uint16_t port, sockaddr_in& a) noexcept
{
    std::memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    return inet_pton(AF_INET, ipv4, &a.sin_addr) == 1;
}

void bump(std::uint32_t& c) noexcept
{
    if (c != 0xFFFFFFFFU)
    {
        ++c;
    }
}
} // namespace

udp_socket::~udp_socket()
{
    close();
}

status udp_socket::open(const char* ipv4, std::uint16_t port) noexcept
{
    close();
    sockaddr_in a{};
    if (!make_addr(ipv4, port, a))
    {
        return status::invalid_argument;
    }
    m_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (m_fd < 0)
    {
        return status::io_error;
    }
    if (::connect(m_fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0)
    {
        const int e = errno;
        close();
        errno = e;
        return status::io_error;
    }
    return status::ok;
}

void udp_socket::close() noexcept
{
    if (m_fd >= 0)
    {
        ::close(m_fd);
        m_fd = -1;
    }
}

sinks::transport udp_socket::transport() noexcept
{
    return {&udp_socket::write, nullptr, this};
}

std::size_t udp_socket::write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
{
    auto* self = static_cast<udp_socket*>(ctx);
    if (self->m_fd < 0)
    {
        bump(self->m_stats.errors);
        return sinks::k_transport_error; // closed: datagram lost, count failure without wedging
    }
    const ssize_t n = ::send(self->m_fd, data, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n >= 0)
    {
        return static_cast<std::size_t>(n);
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS)
    {
        bump(self->m_stats.would_block);
        return 0;
    }
    bump(self->m_stats.errors); // e.g. ECONNREFUSED from an earlier ICMP error, EMSGSIZE
    return sinks::k_transport_error;
}

tcp_socket::~tcp_socket()
{
    close();
}

status tcp_socket::connect(const char* ipv4, std::uint16_t port, int timeout_ms) noexcept
{
    const std::size_t n = std::strlen(ipv4);
    if (n >= sizeof m_host)
    {
        return status::invalid_argument;
    }
    std::memcpy(m_host, ipv4, n + 1);
    m_port = port;
    return reconnect(timeout_ms);
}

status tcp_socket::reconnect(int timeout_ms) noexcept
{
    close();
    sockaddr_in a{};
    if (!make_addr(m_host, m_port, a))
    {
        return status::invalid_argument;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return status::io_error;
    }
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0)
    {
        if (errno != EINPROGRESS)
        {
            ::close(fd);
            return status::io_error;
        }
        pollfd p{fd, POLLOUT, 0};
        int err = 0;
        socklen_t len = sizeof err;
        if (::poll(&p, 1, timeout_ms) != 1 ||
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0)
        {
            ::close(fd);
            return status::io_error;
        }
    }
    m_fd = fd;
    m_want_writable = false;
    if (m_sink != nullptr)
    {
        m_sink->notify_connected();
    }
    return status::ok;
}

void tcp_socket::close() noexcept
{
    if (m_fd >= 0)
    {
        ::close(m_fd);
        m_fd = -1;
    }
}

void tcp_socket::fail() noexcept
{
    bump(m_stats.errors);
    bump(m_stats.disconnects);
    close();
    if (m_sink != nullptr)
    {
        m_sink->notify_disconnected();
    }
}

bool tcp_socket::service(int timeout_ms) noexcept
{
    if (m_fd < 0 || !m_want_writable)
    {
        return false;
    }
    pollfd p{m_fd, POLLOUT, 0};
    const int r = ::poll(&p, 1, timeout_ms);
    if (r == 1 && (p.revents & (POLLERR | POLLHUP)) != 0)
    {
        fail();
        return false;
    }
    if (r == 1 && (p.revents & POLLOUT) != 0)
    {
        m_want_writable = false;
        if (m_sink != nullptr)
        {
            m_sink->notify_writable();
        }
        return true;
    }
    return false;
}

sinks::transport tcp_socket::transport() noexcept
{
    return {&tcp_socket::write, nullptr, this};
}

std::size_t tcp_socket::write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
{
    auto* self = static_cast<tcp_socket*>(ctx);
    if (self->m_fd < 0)
    {
        return 0;
    }
    std::size_t done = 0;
    while (done < len)
    {
        const ssize_t n = ::send(self->m_fd, data + done, len - done, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0)
        {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            bump(self->m_stats.would_block);
            self->m_want_writable = true;
            break;
        }
        self->fail();
        break;
    }
    return done;
}

status fd_text_write(void* ctx, const char* text, std::size_t len) noexcept
{
    const int fd = *static_cast<const int*>(ctx);
    std::size_t done = 0;
    while (done < len)
    {
        const ssize_t n = ::write(fd, text + done, len - done);
        if (n > 0)
        {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return done == 0 ? status::would_block : status::io_error;
        }
        return status::io_error;
    }
    return status::ok;
}

} // namespace clio::adapters
