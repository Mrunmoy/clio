// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 07: Standard C/C++/POSIX compatibility bridges (`printf`, `std::clog`, and `syslog(3)`)
// integrated into a single Clio binary ring and drained via a raw file-descriptor text sink.

#include "clio/adapters/posix_socket.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/compat/iostream.hpp"
#include "clio/compat/posix_syslog.hpp"
#include "clio/compat/stdio.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <syslog.h>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
char g_clog_buf[160];
char g_line_buf[256];

std::uint32_t host_pid(void*) noexcept
{
    return static_cast<std::uint32_t>(::getpid());
}

#if defined(__GLIBC__)
ssize_t stdio_cookie_write(void*, const char* buf, size_t size)
{
    const int n = clio::compat::stdio_write(1, buf, static_cast<int>(size));
    return n < 0 ? 0 : static_cast<ssize_t>(n);
}
#endif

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

    // 1. Configure stdio bridge (`clio::compat::stdio_configure`).
    clio::compat::stdio_reset();
    clio::compat::stdio_config stdio_cfg{};
    stdio_cfg.logger = &logger;
    stdio_cfg.out_level = clio::level::info;
    stdio_cfg.err_level = clio::level::error;
    clio::compat::stdio_configure(stdio_cfg);

    // 2. Configure POSIX syslog bridge (interposed via clio::compat_posix_syslog_interpose).
    clio::compat::posix_syslog_reset();
    clio::compat::posix_syslog_config sys_cfg{};
    sys_cfg.logger = &logger;
    sys_cfg.pid = &host_pid;
    clio::compat::posix_syslog_configure(sys_cfg);

    // 3. Configure iostream bridge for std::clog.
    clio::compat::log_streambuf clog_buf(g_clog_buf, sizeof g_clog_buf, clio::level::notice,
                                         &logger);

    // Route actual printf() through Clio's stdio_write hook (on bare-metal newlib/picolibc this
    // happens automatically via _write/FDEV_SETUP_STREAM; on glibc we bind a cookie stream).
#if defined(__GLIBC__)
    FILE* orig_stdout = stdout;
    cookie_io_functions_t cookie_fns{};
    cookie_fns.write = &stdio_cookie_write;
    FILE* clio_stdout = ::fopencookie(nullptr, "w", cookie_fns);
    if (clio_stdout == nullptr)
    {
        return 1;
    }
    std::setvbuf(clio_stdout, nullptr, _IOLBF, 0);
    stdout = clio_stdout;
#endif

    // Emit through standard printf, std::clog, and POSIX syslog(3).
    std::printf("Legacy C module initialized (rev=%u)\n", 4U);
    std::fflush(stdout);
#if !defined(__GLIBC__)
    const char fallback_line[] = "Legacy C module initialized (rev=4)\n";
    if (clio::compat::stdio_write(1, fallback_line, static_cast<int>(sizeof(fallback_line) - 1U)) <
        0)
    {
        return 1;
    }
#endif
    clio::compat::stdio_flush();

#if defined(__GLIBC__)
    stdout = orig_stdout;
    std::fclose(clio_stdout);
#endif

    {
        clio::compat::stream_redirect redirect(std::clog, clog_buf);
        std::clog << "C++ subsystem mounted partition " << 2 << '\n';
    }

    ::openlog("clio_demo", LOG_PID, LOG_DAEMON);
    ::syslog(LOG_WARNING, "Disk usage reached %d%%", 88);
    (void)::setlogmask(LOG_UPTO(LOG_ERR));
    ::syslog(LOG_INFO, "This INFO message is suppressed by setlogmask");
    ::syslog(LOG_ERR, "Sensor %s timed out", "imu0");
    ::closelog();

    // Drain using raw fd_text_write (POSIX write(2) on fd 1) so output never loops through stdio.
    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }
    int raw_fd = STDOUT_FILENO;
    clio::sinks::text_sink text_out;
    const clio::sinks::text_writer writer{&clio::adapters::fd_text_write, &raw_fd};
    if (!clio::ok(text_out.init(writer, g_line_buf, sizeof g_line_buf)))
    {
        return 1;
    }
    if (!clio::ok(dispatch.attach(text_out)))
    {
        return 1;
    }

    while (dispatch.drain(32U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    const clio::compat::stdio_stats st_stdio = clio::compat::stdio_statistics();
    const clio::compat::posix_syslog_stats st_sys = clio::compat::posix_syslog_statistics();
    std::printf("Summary: stdio_records=%u clog_records=%u syslog_emitted=%u syslog_masked=%u\n",
                st_stdio.records, clog_buf.records(), st_sys.emitted, st_sys.masked);

    clio::log::install(nullptr);
    return (st_stdio.records >= 1U && clog_buf.records() >= 1U && st_sys.emitted == 2U &&
            st_sys.masked == 1U)
               ? 0
               : 1;
}
