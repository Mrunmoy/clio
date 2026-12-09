// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 08: UART, USB CDC, file, and network (UDP loopback) sink integration through Clio's
// injected `clio::sinks::transport` interface without any external transport libraries.

#include "clio/adapters/posix_socket.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
alignas(8) std::uint8_t g_uart_staging[1024];
alignas(8) std::uint8_t g_usb_staging[1024];
alignas(8) std::uint8_t g_file_staging[1024];
alignas(8) std::uint8_t g_net_staging[1024];

// 1. Simulated UART TX FIFO: accepts at most 16 bytes per write() until drained by TX-empty ISR.
struct uart_tx_sim
{
    std::size_t fifo_space = 16U;
    std::size_t total_rx = 0U;

    static std::size_t write(void* ctx, const std::uint8_t*, std::size_t len) noexcept
    {
        auto* u = static_cast<uart_tx_sim*>(ctx);
        const std::size_t n = std::min(len, u->fifo_space);
        u->fifo_space -= n;
        u->total_rx += n;
        return n;
    }
};

// 2. Simulated USB CDC bulk IN endpoint supporting disconnect/reconnect notifications.
struct usb_cdc_sim
{
    bool connected = false;
    std::size_t total_rx = 0U;

    static std::size_t write(void* ctx, const std::uint8_t*, std::size_t len) noexcept
    {
        auto* u = static_cast<usb_cdc_sim*>(ctx);
        if (!u->connected)
        {
            return 0U;
        }
        u->total_rx += len;
        return len;
    }
};

// 3. POSIX file transport writing directly to a file descriptor.
struct file_transport_ctx
{
    int fd = -1;

    static std::size_t write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
    {
        auto* f = static_cast<file_transport_ctx*>(ctx);
        if (f->fd < 0)
        {
            return clio::sinks::k_transport_error;
        }
        const ssize_t n = ::write(f->fd, data, len);
        return n < 0 ? clio::sinks::k_transport_error : static_cast<std::size_t>(n);
    }
};

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring)))
    {
        return 1;
    }
    clio::log::install(&logger);

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }

    // Sink 1: UART with short-write + notify_writable().
    uart_tx_sim uart{};
    clio::sinks::stream_sink uart_sink;
    clio::sinks::stream_sink_config uart_cfg{};
    uart_cfg.transport_notifies = true;
    uart_cfg.start_connected = true;
    if (!clio::ok(uart_sink.init({&uart_tx_sim::write, nullptr, &uart}, g_uart_staging,
                                 sizeof g_uart_staging, uart_cfg)))
    {
        return 1;
    }

    // Sink 2: USB CDC starting disconnected, then connecting later.
    usb_cdc_sim usb{};
    clio::sinks::stream_sink usb_sink;
    clio::sinks::stream_sink_config usb_cfg{};
    usb_cfg.transport_notifies = true;
    usb_cfg.start_connected = false;
    usb_cfg.resync_delimiter = true;
    if (!clio::ok(usb_sink.init({&usb_cdc_sim::write, nullptr, &usb}, g_usb_staging,
                                sizeof g_usb_staging, usb_cfg)))
    {
        return 1;
    }

    // Sink 3: File capture sink writing CLIOCAP1 + COBS frames to a temporary file.
    char tmp_path[] = "/tmp/clio_ex08_XXXXXX";
    const int file_fd = ::mkstemp(tmp_path);
    if (file_fd < 0)
    {
        std::fprintf(stderr, "mkstemp failed\n");
        return 1;
    }
    const char magic[8] = {'C', 'L', 'I', 'O', 'C', 'A', 'P', '1'};
    if (::write(file_fd, magic, sizeof magic) != static_cast<ssize_t>(sizeof magic))
    {
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }
    file_transport_ctx file_ctx{file_fd};
    clio::sinks::stream_sink file_sink;
    clio::sinks::stream_sink_config file_cfg{};
    file_cfg.transport_notifies = false;
    if (!clio::ok(file_sink.init({&file_transport_ctx::write, nullptr, &file_ctx}, g_file_staging,
                                 sizeof g_file_staging, file_cfg)))
    {
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }

    // Sink 4: Loopback UDP network sink using clio::adapters::udp_socket.
    const int rx_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (rx_fd < 0)
    {
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }
    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0;
    if (::bind(rx_fd, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof bind_addr) != 0)
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }
    socklen_t addr_len = sizeof bind_addr;
    if (::getsockname(rx_fd, reinterpret_cast<sockaddr*>(&bind_addr), &addr_len) != 0)
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }
    const std::uint16_t udp_port = ntohs(bind_addr.sin_port);

    clio::adapters::udp_socket udp_tx;
    if (!clio::ok(udp_tx.open("127.0.0.1", udp_port)))
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }
    clio::sinks::stream_sink net_sink;
    clio::sinks::stream_sink_config net_cfg{};
    net_cfg.datagram = true;
    net_cfg.transport_notifies = false;
    net_cfg.resync_delimiter = false;
    if (!clio::ok(net_sink.init(udp_tx.transport(), g_net_staging, sizeof g_net_staging, net_cfg)))
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }

    if (!clio::ok(dispatch.attach(uart_sink)) || !clio::ok(dispatch.attach(usb_sink)) ||
        !clio::ok(dispatch.attach(file_sink)) || !clio::ok(dispatch.attach(net_sink)))
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }

    // Emit records: USB is initially disconnected (stages frames), UART hits short writes.
    CLIO_INFO("Multi-transport telemetry frame {}", 1U);
    CLIO_WARNING("Power rail ripple {} mV", 42U);
    CLIO_ERROR("Link check event {}", 3U);

    while (dispatch.drain(16U) != 0U)
    {
    }

    // Simulate UART TX-empty interrupts until all staged bytes are transmitted.
    while (uart_sink.staged_bytes() > 0U)
    {
        uart.fifo_space = 16U;
        uart_sink.notify_writable();
        dispatch.poll();
    }

    // Simulate USB host enumeration & reconnect: sends resync 0x00 and flushes staged frames.
    usb.connected = true;
    usb_sink.notify_connected();
    dispatch.poll();

    if (!clio::ok(dispatch.flush()))
    {
        ::close(rx_fd);
        ::close(file_fd);
        ::unlink(tmp_path);
        return 1;
    }

    // Read received UDP datagrams on loopback receiver.
    ::fcntl(rx_fd, F_SETFL, O_NONBLOCK);
    std::uint32_t udp_datagrams = 0U;
    std::uint8_t rx_buf[512];
    while (::recv(rx_fd, rx_buf, sizeof rx_buf, 0) > 0)
    {
        ++udp_datagrams;
    }

    const clio::sinks::stream_stats uart_st = uart_sink.stream_statistics();
    const clio::sinks::stream_stats usb_st = usb_sink.stream_statistics();
    const clio::sinks::stream_stats file_st = file_sink.stream_statistics();
    const clio::sinks::stream_stats net_st = net_sink.stream_statistics();

    std::printf("Summary: uart_bytes=%u(short=%u) usb_bytes=%u(reconnects=%u) "
                "file_bytes=%u udp_bytes=%u(datagrams=%u)\n",
                uart_st.bytes_written, uart_st.short_writes, usb_st.bytes_written,
                usb_st.reconnects, file_st.bytes_written, net_st.bytes_written, udp_datagrams);

    ::close(rx_fd);
    ::close(file_fd);
    ::unlink(tmp_path);
    clio::log::install(nullptr);

    return (uart_st.bytes_written > 0U && uart_st.short_writes > 0U && usb_st.bytes_written > 0U &&
            usb_st.reconnects >= 1U && file_st.bytes_written > 0U && udp_datagrams == 3U)
               ? 0
               : 1;
}
