// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/compat/iostream.hpp"
#include "clio/compat/line_assembler.hpp"
#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"

#include <cstdlib>
#include <exception>

CLIO_COMPAT_TEXT_DICTIONARY("iostream");

namespace clio::compat
{

namespace
{
constexpr std::uint16_t k_module = module_id("iostream");

std::atomic<log::logger*> g_terminate_logger{nullptr};
std::terminate_handler g_previous_terminate = nullptr;

[[noreturn]] void on_terminate() noexcept
{
    log::logger* lg = g_terminate_logger.load(std::memory_order_acquire);
    if (lg == nullptr)
    {
        lg = log::installed();
    }
    if (lg != nullptr)
    {
        (void)lg->emit_text(k_module, level::critical, text_event_id<"iostream">(level::critical),
                            "std::terminate called");
    }
    if (g_previous_terminate != nullptr)
    {
        g_previous_terminate();
    }
    std::abort();
}
#if !defined(__NEWLIB__) && !defined(__PICOLIBC__)
thread_local bool t_in_iostream_emit = false;
struct reentrancy_guard
{
    bool reentered;
    reentrancy_guard() noexcept
        : reentered(t_in_iostream_emit)
    {
        if (!reentered)
        {
            t_in_iostream_emit = true;
        }
    }
    ~reentrancy_guard()
    {
        if (!reentered)
        {
            t_in_iostream_emit = false;
        }
    }
    reentrancy_guard(const reentrancy_guard&) = delete;
    reentrancy_guard& operator=(const reentrancy_guard&) = delete;
};
#else
std::atomic<bool> g_in_iostream_emit{false};
struct reentrancy_guard
{
    bool reentered;
    reentrancy_guard() noexcept
        : reentered(g_in_iostream_emit.exchange(true, std::memory_order_acquire))
    {
    }
    ~reentrancy_guard()
    {
        if (!reentered)
        {
            g_in_iostream_emit.store(false, std::memory_order_release);
        }
    }
    reentrancy_guard(const reentrancy_guard&) = delete;
    reentrancy_guard& operator=(const reentrancy_guard&) = delete;
};
#endif
} // namespace

log_streambuf::log_streambuf(char* buffer, std::size_t capacity, level lvl,
                             log::logger* lg) noexcept
    : m_asm(buffer, buffer != nullptr ? capacity : 0)
    , m_unbuffered(buffer == nullptr || capacity == 0)
    , m_level(lvl)
    , m_logger(lg)
{
    setp(nullptr, nullptr); // every character goes through overflow()/xsputn()
}

log_streambuf::~log_streambuf()
{
    emit_partial();
}

void log_streambuf::emit(void* ctx, std::string_view line, bool) noexcept
{
    auto* self = static_cast<log_streambuf*>(ctx);
    log::logger* lg = self->m_logger != nullptr ? self->m_logger : log::installed();
    if (lg != nullptr &&
        ok(lg->emit_text(k_module, self->m_level, text_event_id<"iostream">(self->m_level), line)))
    {
        saturating_increment(self->m_records);
    }
    else
    {
        saturating_increment(self->m_dropped);
    }
}

void log_streambuf::put(const char* s, std::size_t n) noexcept
{
    const reentrancy_guard re;
    if (re.reentered)
    {
        saturating_increment(m_dropped);
        return;
    }
    if (m_busy.exchange(true, std::memory_order_acquire))
    {
        std::string_view v(s, n);
        while (!v.empty() && v.back() == '\n')
        {
            v.remove_suffix(1);
        }
        emit(this, v, true);
        return;
    }
    if (m_unbuffered)
    {
        // No buffer: one record per write.
        std::string_view v(s, n);
        while (!v.empty() && v.back() == '\n')
        {
            v.remove_suffix(1);
        }
        if (!v.empty())
        {
            emit(this, v, false);
        }
    }
    else
    {
        m_asm.write(s, n, &emit, this);
    }
    m_busy.store(false, std::memory_order_release);
}

void log_streambuf::emit_partial() noexcept
{
    const reentrancy_guard re;
    if (re.reentered)
    {
        return;
    }
    if (m_busy.exchange(true, std::memory_order_acquire))
    {
        return;
    }
    (void)m_asm.flush(&emit, this);
    m_busy.store(false, std::memory_order_release);
}

log_streambuf::int_type log_streambuf::overflow(int_type ch)
{
    if (traits_type::eq_int_type(ch, traits_type::eof()))
    {
        return traits_type::not_eof(ch);
    }
    const char c = traits_type::to_char_type(ch);
    put(&c, 1);
    return ch;
}

std::streamsize log_streambuf::xsputn(const char_type* s, std::streamsize n)
{
    if (n <= 0)
    {
        return 0;
    }
    put(s, static_cast<std::size_t>(n));
    return n;
}

int log_streambuf::sync()
{
    return 0;
}

std::terminate_handler install_terminate_hook(log::logger* lg) noexcept
{
    g_terminate_logger.store(lg, std::memory_order_release);
    std::terminate_handler prev = std::set_terminate(&on_terminate);
    if (prev != &on_terminate)
    {
        g_previous_terminate = prev;
    }
    return prev;
}

} // namespace clio::compat
