// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real POSIX signals: a forked child installs the handlers over a store in a shared mapping
// (standing in for retained RAM), faults, and dies with the signal. The parent then attaches the
// store as a "rebooted" system would and checks the record and the text written to a pipe.

#include "clio/crash/decode.hpp"
#include "clio/crash/posix.hpp"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace clio;
using namespace clio::crash;

namespace
{
constexpr std::size_t k_retained = 8192;

struct probe final : record_visitor
{
    record_header h;
    std::uint32_t signo = 0;
    bool have_addr = false;
    std::uint64_t addr = 1;
    bool have_pc = false;
    std::size_t snapshot = 0;
    void on_header(const record_header& x) noexcept override
    {
        h = x;
    }
    void on_fault_status(std::uint8_t id, std::uint32_t v) noexcept override
    {
        if (id == fsr_posix::signo)
        {
            signo = v;
        }
    }
    void on_fault_address(std::uint64_t a, address_source s) noexcept override
    {
        have_addr = s == address_source::signal_addr;
        addr = a;
    }
    void on_register(std::uint8_t id, std::uint64_t) noexcept override
    {
        have_pc = have_pc || id == pc_register(h.arch);
    }
    void on_stack_snapshot(std::uint64_t, bytes_view b) noexcept override
    {
        snapshot = b.size;
    }
};

struct result
{
    int term_signal = 0;
    std::string text;
    probe p;
    status read = status::not_found;
};

// The fault runs in a child process; nothing in it returns.
template <typename Fault>
result run_child(Fault fault)
{
    void* shared =
        mmap(nullptr, k_retained, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    EXPECT_NE(shared, MAP_FAILED);
    int fds[2];
    EXPECT_EQ(pipe(fds), 0);
    const pid_t pid = fork();
    if (pid == 0)
    {
        close(fds[0]);
        static emergency_store store;
        store_config sc;
        sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
        if (store.attach(sc) != status::ok)
        {
            _exit(90);
        }
        static posix::fd_sink sink;
        sink.fd = fds[1];
        // Allow the snapshot to read the thread stack around this frame.
        static memory_region region;
        // The real frame (ASan may move locals to a fake stack).
        const auto sp_near = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
        region.base = (sp_near & ~std::uintptr_t{0xFFF}) - 0x10000;
        region.size = 0x20000;
        static capture_config cfg;
        cfg.store = &store;
        cfg.regions = {&region, 1};
        cfg.output = posix::fd_output(sink);
        install(&cfg);
        static std::uint8_t altstack[64 * 1024];
        if (posix::install_handlers(altstack, sizeof altstack) != status::ok)
        {
            _exit(91);
        }
        fault();
        _exit(92);
    }
    close(fds[1]);
    result res;
    char buf[512];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof buf)) > 0)
    {
        res.text.append(buf, static_cast<std::size_t>(n));
    }
    close(fds[0]);
    int st = 0;
    EXPECT_EQ(waitpid(pid, &st, 0), pid);
    if (WIFSIGNALED(st))
    {
        res.term_signal = WTERMSIG(st);
    }
    emergency_store after;
    store_config sc;
    sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
    boot_scan scan;
    EXPECT_EQ(after.attach(sc, &scan), status::ok);
    EXPECT_EQ(scan.captured, 1);
    bytes_view rec;
    res.read = after.read(0, rec);
    if (res.read == status::ok)
    {
        EXPECT_EQ(parse(rec, res.p), status::ok);
    }
    munmap(shared, k_retained);
    return res;
}

// A deliberate SIGSEGV. UBSan would report the null store and abort first, which is not
// the fault under test, so the check is turned off for this function only.
[[gnu::noinline]] __attribute__((no_sanitize("undefined"))) void null_write()
{
    *static_cast<volatile int*>(nullptr) = 1;
}
} // namespace

TEST(CrashPosix, SegfaultCapturedThenProcessDiesWithSignal)
{
    const result r = run_child(null_write);
    EXPECT_EQ(r.term_signal, SIGSEGV);
    ASSERT_EQ(r.read, status::ok);
    EXPECT_EQ(r.p.h.kind, fault_kind::posix_signal);
    EXPECT_EQ(r.p.signo, static_cast<std::uint32_t>(SIGSEGV));
    EXPECT_TRUE(r.p.have_addr);
    EXPECT_EQ(r.p.addr, 0U);
#if defined(__x86_64__) || defined(__aarch64__)
    EXPECT_TRUE(r.p.have_pc);
    EXPECT_NE(r.p.h.flags & flag::frame_valid, 0);
    EXPECT_GT(r.p.snapshot, 0U);
#endif
    EXPECT_NE(r.text.find("=== CRASH DUMP BEGIN ==="), std::string::npos);
    EXPECT_NE(r.text.find("Fault: Signal"), std::string::npos);
    EXPECT_NE(r.text.find("  -> SIGSEGV code="), std::string::npos);
    EXPECT_NE(r.text.find("=== CRASH DUMP END ==="), std::string::npos);
}

TEST(CrashPosix, AbortCaptured)
{
    const result r = run_child([] { std::abort(); });
    EXPECT_EQ(r.term_signal, SIGABRT);
    ASSERT_EQ(r.read, status::ok);
    EXPECT_EQ(r.p.signo, static_cast<std::uint32_t>(SIGABRT));
    EXPECT_FALSE(r.p.have_addr);
}

TEST(CrashPosix, IllegalInstructionCaptured)
{
    const result r = run_child([] { __builtin_trap(); });
    EXPECT_TRUE(r.term_signal == SIGILL || r.term_signal == SIGTRAP);
    ASSERT_EQ(r.read, status::ok);
    EXPECT_EQ(r.p.signo, static_cast<std::uint32_t>(r.term_signal));
}

#if defined(__x86_64__)
TEST(CrashPosix, IntegerDivideByZeroCaptured)
{
    const result r = run_child(
        []
        {
            // idiv in assembly: a C++ division by zero is UB and UBSan would intercept it.
            volatile int zero = 0;
            int q = 1;
            __asm__ volatile("cltd\n\tidivl %1" : "+a"(q) : "r"(zero) : "edx");
        });
    EXPECT_EQ(r.term_signal, SIGFPE);
    ASSERT_EQ(r.read, status::ok);
    EXPECT_EQ(r.p.signo, static_cast<std::uint32_t>(SIGFPE));
}
#endif

TEST(CrashPosix, DecodeWithoutContextIsPartial)
{
    siginfo_t info{};
    info.si_signo = SIGBUS;
    info.si_code = 0; // user-sent: si_addr is not a fault address
    fault_report r;
    posix::decode_signal(SIGBUS, &info, nullptr, r);
    EXPECT_EQ(r.kind, fault_kind::posix_signal);
    EXPECT_EQ(r.address_count, 0);
    EXPECT_NE(r.flags & flag::registers_partial, 0);
    EXPECT_FALSE(r.sp_valid);
}
