// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#define CLIO_COMPAT_IMPLEMENTATION 1

#include "clio/compat/posix_syslog.hpp"

#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <type_traits>

CLIO_COMPAT_TEXT_DICTIONARY("syslog");

namespace clio::compat
{

namespace
{
constexpr std::uint16_t k_module = module_id("syslog");

std::atomic<const char*> g_ident{nullptr};
std::atomic<int> g_option{0};
std::atomic<int> g_facility{LOG_USER};
std::atomic<int> g_mask{0xFF};
posix_syslog_config g_cfg{};
std::atomic<std::uint32_t> g_emitted{0};
std::atomic<std::uint32_t> g_masked{0};
std::atomic<std::uint32_t> g_dropped{0};

const char* safe_strerror(int err, char* buf, std::size_t cap) noexcept
{
    if (cap == 0)
    {
        return "";
    }
    buf[0] = '\0';
#if defined(__unix__) || defined(__APPLE__)
    auto r = ::strerror_r(err, buf, cap);
    if constexpr (std::is_same_v<decltype(r), char*>)
    {
        return r != nullptr ? r : buf;
    }
    else
    {
        return r == 0 ? buf : "Unknown error";
    }
#else
    const char* s = std::strerror(err);
    return s != nullptr ? s : "";
#endif
}

bool has_percent_m(const char* fmt) noexcept
{
    for (std::size_t i = 0; fmt[i] != '\0'; ++i)
    {
        if (fmt[i] == '%')
        {
            if (fmt[i + 1] == '%')
            {
                ++i;
            }
            else if (fmt[i + 1] == 'm')
            {
                return true;
            }
        }
    }
    return false;
}

bool is_printf_spec_prefix(char c) noexcept
{
    return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == ' ' || c == '#' || c == '\'' ||
           c == '.' || c == '*' || c == '$' || c == 'h' || c == 'l' || c == 'j' || c == 'z' ||
           c == 't' || c == 'L';
}

bool is_printf_conv(char c) noexcept
{
    switch (c)
    {
        case 'd':
        case 'i':
        case 'o':
        case 'u':
        case 'x':
        case 'X':
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
        case 'c':
        case 's':
        case 'p':
        case 'n': return true;
        default: return false;
    }
}

// Copies fmt into out replacing %m by strerror_r(err) (escaped for printf). Bounded, and never
// leaves an incomplete printf conversion specifier at the truncation boundary.
void expand_percent_m(const char* fmt, int err, char* out, std::size_t cap) noexcept
{
    if (cap == 0)
    {
        return;
    }
    std::size_t o = 0;
    for (std::size_t i = 0; fmt[i] != '\0'; ++i)
    {
        if (fmt[i] == '%')
        {
            if (fmt[i + 1] == '%')
            {
                if (o + 2 >= cap)
                {
                    break;
                }
                out[o++] = '%';
                out[o++] = '%';
                ++i;
            }
            else if (fmt[i + 1] == 'm')
            {
                char errbuf[128];
                const char* msg = safe_strerror(err, errbuf, sizeof errbuf);
                bool full = false;
                for (std::size_t k = 0; msg[k] != '\0'; ++k)
                {
                    if (msg[k] == '%')
                    {
                        if (o + 2 >= cap)
                        {
                            full = true;
                            break;
                        }
                        out[o++] = '%';
                        out[o++] = '%';
                    }
                    else
                    {
                        if (o + 1 >= cap)
                        {
                            full = true;
                            break;
                        }
                        out[o++] = msg[k];
                    }
                }
                if (full)
                {
                    break;
                }
                ++i;
            }
            else
            {
                std::size_t j = i + 1;
                while (fmt[j] != '\0' && is_printf_spec_prefix(fmt[j]))
                {
                    ++j;
                }
                if (!is_printf_conv(fmt[j]))
                {
                    // Incomplete or unknown trailing specifier: stop before '%' to avoid UB.
                    break;
                }
                const std::size_t spec_len = j - i + 1;
                if (o + spec_len >= cap)
                {
                    // Whole specifier does not fit: stop before '%' so vsnprintf never sees a
                    // truncated conversion specifier.
                    break;
                }
                std::memcpy(out + o, fmt + i, spec_len);
                o += spec_len;
                i = j;
            }
        }
        else
        {
            if (o + 1 >= cap)
            {
                break;
            }
            out[o++] = fmt[i];
        }
    }
    out[o] = '\0';
}
} // namespace

void posix_syslog_configure(const posix_syslog_config& cfg) noexcept
{
    g_cfg = cfg;
}

posix_syslog_stats posix_syslog_statistics() noexcept
{
    return {g_emitted.load(std::memory_order_relaxed), g_masked.load(std::memory_order_relaxed),
            g_dropped.load(std::memory_order_relaxed)};
}

void posix_syslog_reset() noexcept
{
    g_cfg = {};
    g_ident.store(nullptr);
    g_option.store(0);
    g_facility.store(LOG_USER);
    g_mask.store(0xFF);
    g_emitted.store(0);
    g_masked.store(0);
    g_dropped.store(0);
}

} // namespace clio::compat

using namespace clio;
using namespace clio::compat;

extern "C" void clio_openlog(const char* ident, int option, int facility)
{
    g_ident.store(ident, std::memory_order_release);
    g_option.store(option, std::memory_order_relaxed);
    if (facility != 0 && (facility & ~LOG_FACMASK) == 0)
    {
        g_facility.store(facility, std::memory_order_relaxed);
    }
}

extern "C" void clio_closelog(void)
{
    g_ident.store(nullptr, std::memory_order_release);
    g_option.store(0, std::memory_order_relaxed);
}

extern "C" int clio_setlogmask(int mask)
{
    // POSIX: a mask of 0 leaves the current mask unchanged.
    return mask == 0 ? g_mask.load(std::memory_order_relaxed)
                     : g_mask.exchange(mask, std::memory_order_acq_rel);
}

extern "C" void clio_vsyslog(int priority, const char* format, va_list ap)
{
    const int saved_errno = errno;
    const int severity = priority & LOG_PRIMASK;
    if ((LOG_MASK(severity) & g_mask.load(std::memory_order_relaxed)) == 0)
    {
        saturating_increment(g_masked);
        return;
    }
    if (format == nullptr)
    {
        return;
    }
    const auto lvl = from_syslog_severity(static_cast<std::uint8_t>(severity));
    char line[CLIO_COMPAT_SYSLOG_LINE];
    std::size_t n = 0;
    const char* ident = g_ident.load(std::memory_order_acquire);
    const int option = g_option.load(std::memory_order_relaxed);
    if (ident != nullptr)
    {
        int k = 0;
        if ((option & LOG_PID) != 0 && g_cfg.pid != nullptr)
        {
            k = std::snprintf(line, sizeof line, "%s[%lu]: ", ident,
                              static_cast<unsigned long>(g_cfg.pid(g_cfg.pid_ctx)));
        }
        else
        {
            k = std::snprintf(line, sizeof line, "%s: ", ident);
        }
        n = k < 0 ? 0
                  : (static_cast<std::size_t>(k) < sizeof line ? static_cast<std::size_t>(k)
                                                               : sizeof line - 1);
    }
    char fmt_buf[CLIO_COMPAT_SYSLOG_LINE];
    const char* fmt = format;
    if (has_percent_m(format))
    {
        expand_percent_m(format, saved_errno, fmt_buf, sizeof fmt_buf);
        fmt = fmt_buf;
    }
    const int k = std::vsnprintf(line + n, sizeof line - n, fmt, ap);
    if (k > 0)
    {
        n += static_cast<std::size_t>(k) < sizeof line - n ? static_cast<std::size_t>(k)
                                                           : sizeof line - n - 1;
    }
    while (n > 0 && line[n - 1] == '\n')
    {
        --n;
    }
    if ((option & LOG_PERROR) != 0 && g_cfg.perror_write != nullptr)
    {
        g_cfg.perror_write(g_cfg.perror_ctx, line, n);
        g_cfg.perror_write(g_cfg.perror_ctx, "\n", 1);
    }
#if CLIO_ENABLE && CLIO_ENABLE_SYSLOG_COMPAT
    log::logger* lg = g_cfg.logger != nullptr ? g_cfg.logger : log::installed();
#else
    log::logger* lg = nullptr; // compiled out: messages are counted as dropped
#endif
    if (lg != nullptr &&
        ok(lg->emit_text(k_module, lvl, text_event_id<"syslog">(lvl), std::string_view(line, n))))
    {
        saturating_increment(g_emitted);
    }
    else
    {
        saturating_increment(g_dropped);
    }
    errno = saved_errno;
}

extern "C" void clio_syslog(int priority, const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    clio_vsyslog(priority, format, ap);
    va_end(ap);
}
