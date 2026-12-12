// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real POSIX signals: a forked child installs the handlers over a store in a shared mapping
// (standing in for retained RAM), faults, and dies with the signal. The parent then attaches the
// store as a "rebooted" system would and checks the record and the text written to a pipe.

#include "clio/crash/decode.hpp"
#include "clio/crash/posix.hpp"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <sched.h>
#include <string>
#include <thread>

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

TEST(CrashPosix, ConcurrentMultiThreadSignalsSerializedWithoutNestedCorruption)
{
    void* shared =
        mmap(nullptr, k_retained, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(shared, MAP_FAILED);
    const pid_t pid = fork();
    if (pid == 0)
    {
        static emergency_store store;
        store_config sc;
        sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
        sc.cores = 1;
        sc.slots_per_core = 2;
        if (store.attach(sc) != status::ok)
        {
            _exit(90);
        }
        static std::atomic<int> in_handler{0};
        static std::atomic<int> nested_seen{0};
        static std::atomic<int> total_calls{0};
        static capture_config cfg;
        cfg.store = &store;
        cfg.on_crash = [](void*, const crash_event& ev) noexcept -> bool
        {
            const int prev = in_handler.fetch_add(1, std::memory_order_acq_rel);
            if (prev != 0 || ev.nested)
            {
                nested_seen.fetch_add(1, std::memory_order_relaxed);
            }
            for (int i = 0; i < 200; ++i)
            {
                sched_yield();
            }
            in_handler.fetch_sub(1, std::memory_order_acq_rel);
            total_calls.fetch_add(1, std::memory_order_relaxed);
            return true; // resume cleanly
        };
        install(&cfg);
        if (posix::install_handlers(nullptr, 0) != status::ok)
        {
            _exit(91);
        }
        std::atomic<bool> go{false};
        auto worker = [&]
        {
            while (!go.load(std::memory_order_acquire))
            {
            }
            raise(SIGTRAP);
        };
        std::thread t1(worker);
        std::thread t2(worker);
        go.store(true, std::memory_order_release);
        t1.join();
        t2.join();
        posix::uninstall_handlers();
        _exit(nested_seen.load() == 0 && total_calls.load() == 2 ? 0 : 95);
    }
    int st = 0;
    ASSERT_EQ(waitpid(pid, &st, 0), pid);
    ASSERT_TRUE(WIFEXITED(st));
    EXPECT_EQ(WEXITSTATUS(st), 0);

    emergency_store after;
    store_config sc;
    sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
    sc.cores = 1;
    sc.slots_per_core = 2;
    boot_scan scan;
    ASSERT_EQ(after.attach(sc, &scan), status::ok);
    EXPECT_EQ(scan.captured, 2);
    for (std::size_t slot = 0; slot < 2; ++slot)
    {
        bytes_view rec;
        ASSERT_EQ(after.read(slot, rec), status::ok);
        record_header h;
        ASSERT_EQ(validate(rec, &h), status::ok);
        EXPECT_EQ(h.flags & flag::nested, 0);
    }
    munmap(shared, k_retained);
}

TEST(CrashPosix, SameThreadNestedSignalDeliveredWithSaNodefer)
{
#if defined(__SANITIZE_THREAD__)
    GTEST_SKIP() << "TSan signal interceptor defers re-entrant raise() of the same signal";
#endif
    void* shared =
        mmap(nullptr, k_retained, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(shared, MAP_FAILED);
    const pid_t pid = fork();
    if (pid == 0)
    {
        static emergency_store store;
        store_config sc;
        sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
        if (store.attach(sc) != status::ok)
        {
            _exit(90);
        }
        static int fired = 0;
        static int nested_events = 0;
        static capture_config cfg;
        cfg.store = &store;
        cfg.context.context_id = [](void*) noexcept { return std::uint32_t{7}; };
        cfg.context_name = [](void*, std::uint32_t, char*, std::size_t) noexcept -> std::size_t
        {
            if (fired++ == 0)
            {
                // Same signal (SIGTRAP) must be delivered immediately because SA_NODEFER is set.
                raise(SIGTRAP);
            }
            return 0;
        };
        cfg.on_crash = [](void*, const crash_event& ev) noexcept -> bool
        {
            if (ev.nested)
            {
                ++nested_events;
            }
            return true;
        };
        install(&cfg);
        if (posix::install_handlers(nullptr, 0) != status::ok)
        {
            _exit(91);
        }
        raise(SIGTRAP);
        posix::uninstall_handlers();
        _exit(nested_events == 1 ? 0 : 96);
    }
    int st = 0;
    ASSERT_EQ(waitpid(pid, &st, 0), pid);
    ASSERT_TRUE(WIFEXITED(st));
    EXPECT_EQ(WEXITSTATUS(st), 0);

    emergency_store after;
    store_config sc;
    sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
    boot_scan scan;
    ASSERT_EQ(after.attach(sc, &scan), status::ok);
    EXPECT_EQ(scan.captured, 1);
    bytes_view rec;
    ASSERT_EQ(after.read(0, rec), status::ok);
    record_header h;
    ASSERT_EQ(validate(rec, &h), status::ok);
    EXPECT_NE(h.flags & flag::nested, 0);
    munmap(shared, k_retained);
}

TEST(CrashPosix, NestedFaultDuringOpenSnapshotTlvPreservesNestedTlv)
{
    void* shared =
        mmap(nullptr, k_retained, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(shared, MAP_FAILED);
    const pid_t pid = fork();
    if (pid == 0)
    {
        const long page = sysconf(_SC_PAGESIZE);
        auto* pages = static_cast<std::uint8_t*>(mmap(nullptr, static_cast<std::size_t>(page * 2),
                                                      PROT_READ | PROT_WRITE,
                                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (pages == MAP_FAILED)
        {
            _exit(89);
        }
        std::memset(pages, 0x5A, static_cast<std::size_t>(page));
        // Guard page: reading across into page 1 triggers a real SIGSEGV while add_snapshot()
        // has tlv::stack_snapshot open on the writer.
        static std::uint8_t* guard_page;
        static std::size_t guard_size;
        guard_page = pages + page;
        guard_size = static_cast<std::size_t>(page);
        if (mprotect(guard_page, guard_size, PROT_NONE) != 0)
        {
            _exit(88);
        }

        static emergency_store store;
        store_config sc;
        sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
        if (store.attach(sc) != status::ok)
        {
            _exit(90);
        }
        static memory_region reg;
        reg.base = reinterpret_cast<std::uintptr_t>(pages);
        reg.size = static_cast<std::size_t>(page * 2);
        static capture_config cfg;
        cfg.store = &store;
        cfg.regions = {&reg, 1};
        cfg.max_snapshot = 64;
        cfg.on_crash = [](void*, const crash_event& ev) noexcept -> bool
        {
            if (ev.nested)
            {
                // Unprotect the guard page so the resumed load in add_snapshot() completes.
                (void)mprotect(guard_page, guard_size, PROT_READ);
                return true;
            }
            return true;
        };
        install(&cfg);
        if (posix::install_handlers(nullptr, 0) != status::ok)
        {
            _exit(91);
        }

        fault_report r;
        r.arch = arch_id::x86_64;
        r.kind = fault_kind::software_request;
        r.sp_valid = true;
        r.sp = reinterpret_cast<std::uintptr_t>(guard_page) - 16U;
        r.snapshot_start = r.sp;
        handle_fault(r);
        posix::uninstall_handlers();
        _exit(0);
    }
    int st = 0;
    ASSERT_EQ(waitpid(pid, &st, 0), pid);
    ASSERT_TRUE(WIFEXITED(st));
    EXPECT_EQ(WEXITSTATUS(st), 0);

    emergency_store after;
    store_config sc;
    sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
    boot_scan scan;
    ASSERT_EQ(after.attach(sc, &scan), status::ok);
    EXPECT_EQ(scan.captured, 1);
    bytes_view rec;
    ASSERT_EQ(after.read(0, rec), status::ok);

    struct nested_probe final : record_visitor
    {
        record_header h;
        int nested_count = 0;
        int snap_count = 0;
        void on_header(const record_header& x) noexcept override
        {
            h = x;
        }
        void on_nested(std::uint8_t, fault_kind, std::uint64_t) noexcept override
        {
            ++nested_count;
        }
        void on_stack_snapshot(std::uint64_t, bytes_view) noexcept override
        {
            ++snap_count;
        }
    } np;
    ASSERT_EQ(parse(rec, np), status::ok);
    EXPECT_NE(np.h.flags & flag::nested, 0);
    EXPECT_EQ(np.nested_count, 1);
    EXPECT_EQ(np.snap_count, 0);
    munmap(shared, k_retained);
}

TEST(CrashPosix, BoundedWaitTerminatesWithSignalWithoutCorruptingStalledOwner)
{
    void* shared =
        mmap(nullptr, k_retained, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(shared, MAP_FAILED);
    const auto t0 = std::chrono::steady_clock::now();
    const pid_t pid = fork();
    if (pid == 0)
    {
        static emergency_store store;
        store_config sc;
        sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
        sc.cores = 1;
        sc.slots_per_core = 2;
        if (store.attach(sc) != status::ok)
        {
            _exit(90);
        }
        static std::atomic<bool> owner_stalled{false};
        static capture_config cfg;
        cfg.store = &store;
        cfg.on_crash = [](void*, const crash_event&) noexcept -> bool
        {
            owner_stalled.store(true, std::memory_order_release);
            // Hold the core slot past the 500 ms bounded wait budget to simulate a wedged
            // handler/sink; the contending thread must time out and terminate the process.
            for (int i = 0; i < 60; ++i)
            {
                const struct timespec pause = {0, 50000000L}; // 50 ms
                (void)::pselect(0, nullptr, nullptr, nullptr, &pause, nullptr);
            }
            return true;
        };
        install(&cfg);
        if (posix::install_handlers(nullptr, 0) != status::ok)
        {
            _exit(91);
        }
        std::thread t1([] { raise(SIGTRAP); });
        std::thread t2(
            []
            {
                while (!owner_stalled.load(std::memory_order_acquire))
                {
                    std::this_thread::yield();
                }
                raise(SIGABRT);
            });
        t1.join();
        t2.join();
        posix::uninstall_handlers();
        _exit(97); // must not be reached: t2 must terminate with SIGABRT on timeout
    }
    int st = 0;
    ASSERT_EQ(waitpid(pid, &st, 0), pid);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    ASSERT_TRUE(WIFSIGNALED(st));
    EXPECT_EQ(WTERMSIG(st), SIGABRT);
    EXPECT_GE(elapsed_ms, 400);
    EXPECT_LT(elapsed_ms, 5000);

    emergency_store after;
    store_config sc;
    sc.retained = {static_cast<std::uint8_t*>(shared), k_retained};
    sc.cores = 1;
    sc.slots_per_core = 2;
    boot_scan scan;
    ASSERT_EQ(after.attach(sc, &scan), status::ok);
    EXPECT_EQ(scan.captured, 1);
    bytes_view rec;
    ASSERT_EQ(after.read(0, rec), status::ok);
    record_header h;
    ASSERT_EQ(validate(rec, &h), status::ok);
    EXPECT_EQ(h.flags & flag::nested, 0);
    munmap(shared, k_retained);
}
