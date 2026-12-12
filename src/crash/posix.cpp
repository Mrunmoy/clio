// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/posix.hpp"

#include <sys/select.h>
#include <unistd.h>

#include <time.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

#include <atomic>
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

static_assert(std::atomic<std::uintptr_t>::is_always_lock_free,
              "POSIX signal slot guard requires lock-free uintptr_t atomics");

struct slot_guard
{
    std::atomic<std::uintptr_t> owner{0};
};
slot_guard s_slot_guards[emergency_store::k_max_cores];

std::uintptr_t current_thread_token() noexcept
{
#if defined(__linux__)
    const long tid = ::syscall(SYS_gettid);
    if (tid > 0)
    {
        return static_cast<std::uintptr_t>(tid);
    }
#endif
    return static_cast<std::uintptr_t>(::getpid());
}

bool monotonic_ns(std::uint64_t& out) noexcept
{
    struct timespec ts = {};
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0)
    {
        return false;
    }
    out = static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
          static_cast<std::uint64_t>(ts.tv_nsec);
    return true;
}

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

    bool resume = false;
    bool acquired_slot = false;
    slot_guard* acquired_guard = nullptr;
    if (r.core < emergency_store::k_max_cores)
    {
        const std::uintptr_t me = current_thread_token();
        slot_guard& g = s_slot_guards[r.core];
        bool have_slot = false;
        // Serialize concurrent crashes from different threads onto the same core slot while
        // allowing same-thread nested signals to re-enter handle_fault() as depth 1.
        // Only POSIX async-signal-safe primitives (clock_gettime, pselect, lock-free atomics)
        // are used. Waiting is bounded by both a 500 ms monotonic wall-clock budget and a hard
        // iteration cap. Because same-thread nested signals unwind strictly LIFO, only the
        // outermost frame that transitioned owner 0 -> me releases owner on exit.
        constexpr std::uint64_t k_wait_budget_ns = 500000000ULL;
        constexpr unsigned k_max_attempts = 5000U;
        std::uint64_t start_ns = 0;
        const bool have_clock = monotonic_ns(start_ns);
        for (unsigned attempt = 0; attempt < k_max_attempts; ++attempt)
        {
            std::uintptr_t expected = 0;
            if (g.owner.compare_exchange_strong(expected, me, std::memory_order_acq_rel,
                                                std::memory_order_acquire))
            {
                have_slot = true;
                acquired_slot = true;
                acquired_guard = &g;
                break;
            }
            if (expected == me)
            {
                have_slot = true;
                break;
            }
            if (have_clock)
            {
                std::uint64_t now_ns = 0;
                if (!monotonic_ns(now_ns) || (now_ns - start_ns) >= k_wait_budget_ns)
                {
                    break;
                }
            }
            const struct timespec pause = {0, attempt < 64U ? 10000L : 100000L}; // 10 us / 100 us
            (void)::pselect(0, nullptr, nullptr, nullptr, &pause, nullptr);
        }
        if (have_slot)
        {
            resume = handle_fault(r);
        }
    }

    if (!resume)
    {
        struct sigaction dfl = {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, nullptr);
        raise(sig);
    }
    if (acquired_slot && acquired_guard != nullptr)
    {
        acquired_guard->owner.store(0, std::memory_order_release);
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
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | (altstack != nullptr ? SA_ONSTACK : 0);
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
