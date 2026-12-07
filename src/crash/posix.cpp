// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/posix.hpp"

#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <signal.h>
#include <ucontext.h>

namespace clio::crash::posix
{

namespace
{
constexpr int k_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};
constexpr std::size_t k_signal_count = sizeof k_signals / sizeof k_signals[0];
struct sigaction s_previous[k_signal_count];
bool s_installed = false;

void on_signal(int sig, siginfo_t* info, void* uc)
{
    const int saved_errno = errno;
    fault_report r;
    decode_signal(sig, info, uc, r);
    const capture_config* cfg = installed();
    if (cfg != nullptr && cfg->context.core_id != nullptr)
    {
        r.core = cfg->context.core_id(cfg->context.ctx);
    }
    r.frame = uc;
    const bool resume = handle_fault(r);
    if (!resume)
    {
        struct sigaction dfl = {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, nullptr);
        raise(sig); // pending until this handler returns (sig is blocked while it runs)
    }
    errno = saved_errno;
}

void flush_sink(void* ctx) noexcept
{
    auto* s = static_cast<fd_sink*>(ctx);
    std::size_t off = 0;
    while (off < s->used)
    {
        const ssize_t n = write(s->fd, s->buf + off, s->used - off);
        if (n <= 0)
        {
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            break;
        }
        off += static_cast<std::size_t>(n);
    }
    s->used = 0;
}

void put_sink(void* ctx, char c) noexcept
{
    auto* s = static_cast<fd_sink*>(ctx);
    if (s->used == sizeof s->buf)
    {
        flush_sink(ctx);
    }
    s->buf[s->used++] = c;
}
} // namespace

void decode_signal(int sig, const siginfo_t* info, const void* ucontext, fault_report& out) noexcept
{
    out.kind = fault_kind::posix_signal;
    out.add_status(fsr_posix::signo, static_cast<std::uint32_t>(sig));
    if (info != nullptr)
    {
        out.add_status(fsr_posix::code, static_cast<std::uint32_t>(info->si_code));
        out.add_status(fsr_posix::err_no, static_cast<std::uint32_t>(info->si_errno));
        // si_code > 0 means the kernel generated the signal for a fault; si_addr is the data
        // address for SIGSEGV/SIGBUS (for SIGILL/SIGFPE it is the instruction address).
        if ((sig == SIGSEGV || sig == SIGBUS) && info->si_code > 0)
        {
            out.add_address(reinterpret_cast<std::uintptr_t>(info->si_addr),
                            address_source::signal_addr);
        }
    }
    const auto* uc = static_cast<const ucontext_t*>(ucontext);
#if defined(__x86_64__) && defined(__linux__)
    out.arch = arch_id::x86_64;
    if (uc == nullptr)
    {
        out.flags |= flag::registers_partial;
        return;
    }
    const greg_t* g = uc->uc_mcontext.gregs;
    const auto u = [](greg_t v) { return static_cast<std::uint64_t>(v); };
    out.add_register(reg_x64::rip, u(g[REG_RIP]));
    out.add_register(reg_x64::rsp, u(g[REG_RSP]));
    out.add_register(reg_x64::rbp, u(g[REG_RBP]));
    out.add_register(reg_x64::rax, u(g[REG_RAX]));
    out.add_register(reg_x64::rdx, u(g[REG_RDX]));
    out.add_register(reg_x64::rcx, u(g[REG_RCX]));
    out.add_register(reg_x64::rbx, u(g[REG_RBX]));
    out.add_register(reg_x64::rsi, u(g[REG_RSI]));
    out.add_register(reg_x64::rdi, u(g[REG_RDI]));
    constexpr int k_hi[] = {REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
    for (std::uint8_t i = 0; i < 8; ++i)
    {
        out.add_register(static_cast<std::uint8_t>(reg_x64::r8 + i), u(g[k_hi[i]]));
    }
    out.add_register(reg_x64::rflags, u(g[REG_EFL]));
    out.add_status(fsr_posix::trapno, static_cast<std::uint32_t>(g[REG_TRAPNO]));
    out.add_status(fsr_posix::error_code, static_cast<std::uint32_t>(g[REG_ERR]));
    out.pc = u(g[REG_RIP]);
    out.sp = u(g[REG_RSP]);
#elif defined(__aarch64__) && defined(__linux__)
    out.arch = arch_id::aarch64;
    if (uc == nullptr)
    {
        out.flags |= flag::registers_partial;
        return;
    }
    const auto& m = uc->uc_mcontext;
    out.add_register(reg_a64::pc, m.pc);
    out.add_register(reg_a64::sp, m.sp);
    for (std::uint8_t i = 0; i < 31; ++i)
    {
        out.add_register(i, m.regs[i]);
    }
    out.add_register(reg_a64::pstate, m.pstate);
    out.pc = m.pc;
    out.sp = m.sp;
#else
    (void)uc;
    out.arch = arch_id::host;
    out.flags |= flag::registers_partial;
    return;
#endif
    out.flags |= flag::frame_valid;
    out.sp_valid = true;
    out.snapshot_start = out.sp;
}

status install_handlers(void* altstack, std::size_t size) noexcept
{
    if (s_installed)
    {
        return status::busy;
    }
    if (altstack != nullptr)
    {
        stack_t ss = {};
        ss.ss_sp = altstack;
        ss.ss_size = size;
        if (size < static_cast<std::size_t>(MINSIGSTKSZ) || sigaltstack(&ss, nullptr) != 0)
        {
            return status::invalid_argument;
        }
    }
    struct sigaction sa = {};
    sa.sa_sigaction = &on_signal;
    sa.sa_flags = SA_SIGINFO | (altstack != nullptr ? SA_ONSTACK : 0);
    sigemptyset(&sa.sa_mask);
    for (std::size_t i = 0; i < k_signal_count; ++i)
    {
        if (sigaction(k_signals[i], &sa, &s_previous[i]) != 0)
        {
            for (std::size_t j = 0; j < i; ++j)
            {
                sigaction(k_signals[j], &s_previous[j], nullptr);
            }
            return status::io_error;
        }
    }
    s_installed = true;
    return status::ok;
}

void uninstall_handlers() noexcept
{
    if (!s_installed)
    {
        return;
    }
    for (std::size_t i = 0; i < k_signal_count; ++i)
    {
        sigaction(k_signals[i], &s_previous[i], nullptr);
    }
    s_installed = false;
}

emergency_output fd_output(fd_sink& sink) noexcept
{
    emergency_output o;
    o.put_char = &put_sink;
    o.flush = &flush_sink;
    o.ctx = &sink;
    return o;
}

} // namespace clio::crash::posix
