// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/compat/line_assembler.hpp"
#include "clio/compat/stdio.hpp"
#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>

CLIO_COMPAT_TEXT_DICTIONARY("stdio");

namespace clio::compat
{

namespace
{
struct stream_state
{
    explicit stream_state(int f) noexcept
        : fd(f)
    {
    }
    char buf[CLIO_COMPAT_STDIO_LINE]{};
    line_assembler asm_{buf, sizeof buf};
    std::atomic<bool> busy{false};
    int fd;
};

stdio_config g_cfg{};
stream_state g_streams[2]{stream_state{1}, stream_state{2}};
std::atomic<int> g_bypass{0};
std::atomic<std::uint32_t> g_records{0};
std::atomic<std::uint32_t> g_fragments{0};
std::atomic<std::uint32_t> g_bypassed{0};
std::atomic<std::uint32_t> g_discarded{0};

#if !defined(__NEWLIB__) && !defined(__PICOLIBC__)
thread_local bool t_in_stdio_emit = false;
struct reentrancy_guard
{
    bool reentered;
    reentrancy_guard() noexcept
        : reentered(t_in_stdio_emit)
    {
        if (!reentered)
        {
            t_in_stdio_emit = true;
        }
    }
    ~reentrancy_guard()
    {
        if (!reentered)
        {
            t_in_stdio_emit = false;
        }
    }
    reentrancy_guard(const reentrancy_guard&) = delete;
    reentrancy_guard& operator=(const reentrancy_guard&) = delete;
};
#else
std::atomic<bool> g_in_stdio_emit{false};
struct reentrancy_guard
{
    bool reentered;
    reentrancy_guard() noexcept
        : reentered(g_in_stdio_emit.exchange(true, std::memory_order_acquire))
    {
    }
    ~reentrancy_guard()
    {
        if (!reentered)
        {
            g_in_stdio_emit.store(false, std::memory_order_release);
        }
    }
    reentrancy_guard(const reentrancy_guard&) = delete;
    reentrancy_guard& operator=(const reentrancy_guard&) = delete;
};
#endif

constexpr std::uint16_t k_module = module_id("stdio");

log::logger* current_logger() noexcept
{
#if CLIO_ENABLE && CLIO_ENABLE_STDIO_COMPAT
    return g_cfg.logger != nullptr ? g_cfg.logger : log::installed();
#else
    return nullptr; // compiled out: behaves as "no logger"
#endif
}

struct emit_ctx
{
    log::logger* lg;
    level lvl;
};

void emit_line(void* ctx, std::string_view line, bool) noexcept
{
    auto* c = static_cast<emit_ctx*>(ctx);
    if (ok(c->lg->emit_text(k_module, c->lvl, text_event_id<"stdio">(c->lvl), line)))
    {
        saturating_increment(g_records);
    }
    else
    {
        saturating_increment(g_discarded, static_cast<std::uint32_t>(line.size()));
    }
}

int raw_or_fail(int fd, const char* buf, int len) noexcept
{
    if (g_cfg.raw_write != nullptr)
    {
        const int n = g_cfg.raw_write(g_cfg.raw_ctx, fd, buf, len);
        if (n > 0)
        {
            saturating_increment(g_bypassed, static_cast<std::uint32_t>(n));
        }
        return n;
    }
    saturating_increment(g_discarded, static_cast<std::uint32_t>(len));
    if (g_cfg.mode == stdio_mode::report_error)
    {
        errno = EIO;
        return -1;
    }
    return len;
}
} // namespace

void stdio_configure(const stdio_config& cfg) noexcept
{
    g_cfg = cfg;
    g_streams[0].fd = 1;
    g_streams[1].fd = 2;
}

int stdio_write(int fd, const char* buf, int len) noexcept
{
    if (fd != 1 && fd != 2)
    {
        if (g_cfg.other_fd != nullptr)
        {
            return g_cfg.other_fd(g_cfg.other_ctx, fd, buf, len);
        }
        errno = EBADF;
        return -1;
    }
    if (len < 0 || (buf == nullptr && len > 0))
    {
        errno = EINVAL;
        return -1;
    }
    if (len == 0)
    {
        return 0;
    }
    if (g_bypass.load(std::memory_order_acquire) != 0)
    {
        return raw_or_fail(fd, buf, len);
    }
    const reentrancy_guard re;
    if (re.reentered)
    {
        return raw_or_fail(fd, buf, len);
    }
    log::logger* lg = current_logger();
    if (lg == nullptr)
    {
        return raw_or_fail(fd, buf, len);
    }
    stream_state& st = g_streams[fd - 1];
    emit_ctx ctx{lg, fd == 1 ? g_cfg.out_level : g_cfg.err_level};
    const auto n = static_cast<std::size_t>(len);
    if (st.busy.exchange(true, std::memory_order_acquire))
    {
        // Contended from another thread: never wait. Emit these bytes on their own.
        saturating_increment(g_fragments);
        std::string_view s(buf, n);
        while (!s.empty() && s.back() == '\n')
        {
            s.remove_suffix(1);
        }
        emit_line(&ctx, s, true);
        return len;
    }
    st.asm_.write(buf, n, &emit_line, &ctx);
    st.busy.store(false, std::memory_order_release);
    return len;
}

void stdio_flush() noexcept
{
    const reentrancy_guard re;
    if (re.reentered)
    {
        return;
    }
    log::logger* lg = current_logger();
    for (auto& st : g_streams)
    {
        if (lg == nullptr || st.busy.exchange(true, std::memory_order_acquire))
        {
            continue;
        }
        emit_ctx ctx{lg, st.fd == 1 ? g_cfg.out_level : g_cfg.err_level};
        (void)st.asm_.flush(&emit_line, &ctx);
        st.busy.store(false, std::memory_order_release);
    }
}

stdio_stats stdio_statistics() noexcept
{
    return {g_records.load(std::memory_order_relaxed), g_fragments.load(std::memory_order_relaxed),
            g_bypassed.load(std::memory_order_relaxed),
            g_discarded.load(std::memory_order_relaxed)};
}

void stdio_reset() noexcept
{
    for (auto& st : g_streams)
    {
        st.asm_ = line_assembler(st.buf, sizeof st.buf);
        st.busy.store(false, std::memory_order_relaxed);
    }
    g_records.store(0);
    g_fragments.store(0);
    g_bypassed.store(0);
    g_discarded.store(0);
    g_bypass.store(0);
}

stdio_bypass::stdio_bypass() noexcept
{
    g_bypass.fetch_add(1, std::memory_order_acq_rel);
}

stdio_bypass::~stdio_bypass()
{
    g_bypass.fetch_sub(1, std::memory_order_acq_rel);
}

status stdio_bypass_write(void*, const char* text, std::size_t len) noexcept
{
    stdio_bypass guard;
    if (std::fwrite(text, 1, len, stdout) != len || std::fflush(stdout) != 0)
    {
        return status::io_error;
    }
    return status::ok;
}

} // namespace clio::compat

// libc integration. It lives in this object file on purpose: an application that calls
// stdio_configure() pulls this object out of the archive, so the hook below wins over libnosys'
// _write (or is present for picolibc) regardless of link order. On glibc nothing is compiled.
#if defined(__NEWLIB__) && !defined(__PICOLIBC__)

// newlib: every stdio stream ends in _write_r() -> _write(). libstdc++'s std::cout / std::cerr
// use stdio (sync_with_stdio) and reach it too.
extern "C" int _write(int fd, char* buf, int len)
{
    return clio::compat::stdio_write(fd, buf, len);
}

#elif defined(__PICOLIBC__)

namespace
{
int clio_put_stdout(char c, FILE*)
{
    return clio::compat::stdio_write(1, &c, 1) == 1 ? static_cast<unsigned char>(c) : EOF;
}
int clio_put_stderr(char c, FILE*)
{
    return clio::compat::stdio_write(2, &c, 1) == 1 ? static_cast<unsigned char>(c) : EOF;
}
int clio_flush(FILE*)
{
    clio::compat::stdio_flush();
    return 0;
}
FILE clio_stdout = FDEV_SETUP_STREAM(clio_put_stdout, nullptr, clio_flush, _FDEV_SETUP_WRITE);
FILE clio_stderr = FDEV_SETUP_STREAM(clio_put_stderr, nullptr, clio_flush, _FDEV_SETUP_WRITE);
} // namespace

// picolibc's stdio.h declares these as `extern FILE *const`; the application supplies them.
FILE* const stdout = &clio_stdout;
FILE* const stderr = &clio_stderr;

#endif
