# Engineering journal

Running handover log for the Clio engineering mission. Newest entry last. Anyone (human or agent)
picking up the work should read "Current state" and "Next steps" first, then the latest entries.

## Ground rules (from the mission brief and the owner)

- Work only on branch `claude/project-thread-bbe7qk`. Push validated commits there regularly.
  Never force-push, never merge to `main`, never create tags or releases.
- Never commit the Elysium archive or any restricted reference document. At the owner's request
  (2026-12-07) redistributable specifications are committed in `specs/reference/`; POSIX, CTF
  1.8.3, Arm manuals and the COBS paper stay out (no redistribution rights).
- Do not modify other repositories (Elysium, Charon, Iris). They are references only.
- Emulation (QEMU) is not hardware testing; say which one a result comes from.
- Report limits honestly: what was run, for how long, and what was not done.

## Where things are

| Area | Location |
|---|---|
| Normative wire format | docs/EVENT_FORMAT.md |
| Library modules | src/<module>/ (core buffer log sinks trace metrics profile distributed flight_recorder crash journal syslog compat adapters) |
| Build configuration, module registration, profiles | cmake/ClioConfigure.cmake, cmake/clio.cmake |
| Presets (host, sanitizers, TSan, Clang, coverage, fuzz, AArch64, Cortex-M/A) | CMakePresets.json |
| Build/test driver | tools/build.sh `<preset>...` or `--all` |
| Host tools (Python, `clio` CLI) | host/clio_tools, tests under host/tests |
| QEMU crash capture tests | tests/qemu/crash/run.sh |
| QEMU acceptance firmware | examples/qemu_acceptance/run.sh |
| Compile-time elimination test | tests/elimination/check.py (CTest `clio_elimination`), docs/ELIMINATION.md |
| libFuzzer targets | fuzz/cpp, fuzz/CMakeLists.txt (preset host-fuzz); Python fuzzers in fuzz/host |
| Integrity soak | tools/soak/soak.cpp (target `clio_soak`) |
| Specification manifest and fetcher | tools/specifications.json, tools/fetch_specifications.py |

Toolchains available in the cloud container: GCC 13, Clang, arm-none-eabi-gcc,
aarch64-linux-gnu-g++, qemu-system-arm, qemu-aarch64, Python 3.13, rsyslogd.

## Current state (2026-12-07)

Done and pushed:
- Core, wire format v1, MPSC ring, logger, per-module compile-time configuration, profiles.
- All workstream modules integrated; 363 CTest tests pass on host-debug (GCC) and host-clang;
  206 host-tool pytest tests pass.
- QEMU (emulated, not hardware) fault capture on Cortex-M3/M4/M7: 9/9.
- QEMU acceptance demo: full and release-silent builds pass, loss accounting reconciles.
- Compile-time elimination proven: disabled builds generate code identical to an
  uninstrumented baseline on GCC/Clang -O0/-O2 and arm-none-eabi -O0/-Os.

In this commit (2026-12-07 evening, Sydney time):
- Build matrix results: host-sanitizers (ASan+UBSan) 362/362 after a test fix; host-clang
  362/362; aarch64-linux under qemu-aarch64 361/361 after a test fix; host-tsan 363/363 with a
  documented suppression (see findings); Cortex-M0+/M3/M4/M7/A9 library builds compile.
- Five new libFuzzer targets (wire, syslog, W3C trace context, flight-recorder region,
  journal mount) plus the existing crash parser; smoke runs pass.
- Integrity soak runner; spec fetcher (16 documents fetched, 5 manual with reasons).

## Findings log

1. `discard_args` took `const&`; GCC -O0 then treated locals as address-taken and changed the
   code of disabled builds. Fixed (by-value). Found by the elimination test.
2. UBSan aborted the POSIX SIGSEGV capture test on the deliberate null store before the
   signal. Test function marked `no_sanitize("undefined")`.
3. gtest "threadsafe" death tests re-exec the binary, which fails under qemu-aarch64.
   Emulated test runs set `CLIO_EMULATED=1` and use the "fast" style.
4. GCC refuses `atomic_thread_fence` under TSan (-Werror=tsan) in the profiler seqlock.
   `-Wno-tsan` in TSan builds; TSan does not model fences, so the seqlock is not verified by
   TSan.
5. Flight recorder, policy overwrite_oldest: producers that lap the region overwrite bytes a
   slower producer is still writing. Integrity holds by design (header invalidated, CRC
   excludes the record), but it is a formal C++ data race. Suppressed in tests/tsan.supp;
   must be listed in KNOWN_LIMITATIONS. Possible fix: per-record generation check before
   payload copy, or byte-wise relaxed atomics in the copy.
6. libFuzzer wire harness assumed sub-header records round-trip; `unframe_record` rejects
   records shorter than the header by design. Harness corrected.

## Open items / next steps

1. Fuzz: 10-minute campaigns done for all six targets (see entries). Longer campaigns run daily in scheduled.yml.
2. Soak: 1-hour run done (see entries). 8-hour run not done.
3. Watch the first GitHub Actions CI run of ci.yml on the branch and fix what fails there
   (apt package names, runner differences). flake.nix not evaluated (nixpkgs fetch blocked).
   tools/benchmark.sh added (host micro-benchmarks).
4. Docs written 2026-12-07: README, ARCHITECTURE, CONFIGURATION, CAPABILITIES, KNOWN_LIMITATIONS,
   BUFFERING, PROVENANCE, SPECIFICATIONS, TESTING. Keep KNOWN_LIMITATIONS and CAPABILITIES in
   step with results.
5. Known gaps to report or fix: ARMv6-M atomics now provided (single core) and verified for
   logging on QEMU Cortex-M0; trace/metrics/crash not run on ARMv6-M. Journal sequence wrap, nano.specs + iostream link failure,
   device-side dictionary lookup only with alloc placement,
   no hardware validation.
6. EVENT_FORMAT clarifications: done 2026-12-07 (levels/modules per kind, stream model,
   placeholders, bridge ids, cumulative loss counters, kind 8). Note: undelivered records are
   folded into counter 5, there is no counter 9. No device-side kind-8 writer yet.
7. Centralise config macros: CLIO_TRACE_MAX_DEPTH, CLIO_TRACE_MAX_CORES,
   CLIO_METRICS_MAX_BUCKETS, CLIO_METRICS_MAX_LABELS, CLIO_TRACESTATE_MAX_BYTES,
   CLIO_FLIGHT_RECORDER_CS_ONLY.
8. Final engineering report to the owner (mission brief section 54).

## Entries

### 2026-12-07 (UTC morning)
- Repo was empty at start (brief said it had a README). Elysium public repo not reachable;
  used the supplied archive (sha256 9838483f79e126d6ab46b8493e0491a79f3989610e70e9d6c42e808bff50710d),
  never committed.
- Built core and logging; four parallel agents built the workstreams in one tree (worktree
  isolation was not permitted in this environment); one agent hit a rate limit and its QEMU
  crash firmware was finished by hand.
- Owner approved pushing to `claude/project-thread-bbe7qk`.

### 2026-12-07 08:30 UTC
- Added elimination test, fuzz targets, presets, tools/build.sh, soak runner, spec fetcher,
  matrix fixes (findings 1-6). Started this journal at the owner's request.

### 2026-12-07 ~08:35 UTC
- Soak, Release, 3 producers, 1 MiB ring, 100,000,000 operations: PASS, 0 integrity failures,
  61,738,011 delivered + 38,261,989 dropped (ring full, all counted) = attempted; 40.7 s while
  other builds shared the 4 CPUs. Ring corruption flag never set.
- Added CI (ci.yml: host presets, AArch64 under qemu-user, Cortex-M/A builds, QEMU crash and
  acceptance tests, host tools, fuzz smoke, package), scheduled.yml (fuzz campaigns, soak,
  coverage), release.yml (Charon pattern; only from main after green CI; never run during the
  mission). tools/{test,validate,format,fuzz,soak,package,release}.sh.
- ClioInstall.cmake exports clio::<module>; tools/package.sh installs, builds
  tests/package_consumer via find_package(clio) and runs it (host-release passes), and writes
  dist/*.tar.gz + SHA256SUMS for host-release, arm-cortex-m4, aarch64-linux.

### 2026-12-07 ~08:41 UTC
- First GitHub Actions CI run (run 47781692872): libFuzzer smoke, host tools, Cortex-M/A +
  QEMU, and package jobs passed on GitHub runners. Failures: rsyslogd interop (runner AppArmor
  blocks reading the temp config; ci.yml now unloads the rsyslogd profile on the runner), and
  host-clang build (missing <algorithm> includes in three tests; fixed).
- EVENT_FORMAT.md clarified (see item 6). Docs set written (item 4).

### 2026-12-07 ~08:44 UTC
- ARMv6-M: added clio::armv6m_atomics (src/core/arch/armv6m_atomics.c, interrupt-masking
  __atomic_* for sizes 1/2/4/8, bound with asm labels; option CLIO_ARMV6M_ATOMICS, ON in the
  m0plus toolchain file). tests/qemu/armv6m/run.sh on QEMU microbit (Cortex-M0, emulated):
  25,000 records from main + SysTick (609 interrupt records landed while main was producing),
  24,588 emitted, 412 dropped (ring full), 24,588 delivered and verified, 0 failures, PASS.
  Image checked free of LDREX/STREX.

### 2026-12-07 ~08:46 UTC
- Finding 7: the first 10-minute fuzz runs were nearly worthless. Only the harness files were
  instrumented (coverage 11-13 edges for journal and flight region, ~300M execs). The fuzz
  preset now instruments all libraries (-fsanitize=fuzzer-no-link,address,undefined), and the
  journal and flight-recorder harnesses gained a structured mode (byte 0 = 0xA5): build a
  valid journal/region from the input, apply byte edits, then recover. Coverage after 500k runs:
  journal 237, flight region 400, wire 180, syslog 233. Campaign rerun started.
- CI run 47782416786: everything green except host-clang (Clang rejects [[gnu::no_sanitize]];
  switched to __attribute__((no_sanitize))).

### 2026-12-07 ~08:47 UTC
- bench/bench_core.cpp + tools/benchmark.sh. Host x86-64 Release, measured while two fuzzers
  shared the 4 CPUs (so indicative only): CLIO_INFO no args 50.6 ns, 3 ints 67.5 ns, 16-char
  string 59.6 ns, runtime-filtered 0.7 ns, ring reserve+commit+peek+pop 23.1 ns,
  frame_record 48 B 204.5 ns (bitwise CRC-32: a table-driven option would trade 1 KiB of flash
  for speed; not done).

### 2026-12-07 ~08:50 UTC
- Cortex-A9 QEMU crash test added (tests/qemu/crash/armv7a, build_a9.sh; run.sh now 12 cases):
  vexpress-a9 undefined instruction, data abort, prefetch abort (BKPT) all PASS, records
  decoded and symbolicated (clio_qemu_a9_*). QEMU vexpress-a9 ignores accesses to unmapped
  addresses (tried 0x40000000, 0x20000000, 0xE0000000, 0x1F000000), so the data abort is an
  alignment fault.
- Finding 8: with SCTLR.A = 1 still set when capture runs, capture faults again (nested);
  -mno-unaligned-access on Clio sources alone did not fix it (newlib routines). The test's
  abort vector clears SCTLR.A first; documented in KNOWN_LIMITATIONS.
- Finding 9 (CI): DispatcherTest.DetachRaceNeverCallsDetachedSink liveness check flaked on a loaded runner (no delivery within 4000 attach/detach cycles in 7 ms). Safety part passed. Test now keeps cycling, bounded at 20 s, until a delivery happens.

### 2026-12-07 ~08:58 UTC
- Host line coverage (host-coverage preset, gcov JSON summarised): 91.6% of src/ lines
  (6015/6567). Lowest: adapters 70.5% (socket error paths), crash 83.9% (target code not built
  on host). Table in TESTING.md.

### 2026-12-07 ~09:16 UTC
- libFuzzer campaigns, 600 s per target, 2 in parallel, fully instrumented build, ASan+UBSan:
  journal_mount 4.8M execs (cov 237), flight_region 17.4M (401), w3c 141M (249),
  syslog 124M (377), crash_parse 15.1M (487), wire 39.9M (182). No crashes, leaks or UB.
- CI run 47784461577 (commit e4f8303): every job green, including Cortex-A9 and Cortex-M0
  QEMU tests.
- Started tools/soak.sh 100000000 3600 (100M Release, 100M contended, 1 h timed, 10M ASan).

### 2026-12-07 ~10:18 UTC
- tools/soak.sh 100000000 3600 finished, all PASS, 0 integrity failures:
  100M Release/3 producers/1 MiB (35.6 s); 100M Release/8 producers/4 KiB (31.5 s);
  timed 3600 s Release/4 producers/64 KiB: 10,929,983,863 attempted, 3,635,395,820 delivered,
  7,294,588,043 dropped and counted, 11 epochs; 10M ASan+UBSan (5.9 s).
- Soak verifier now also checks the string argument; `--self-test 1` proves a corrupted
  record is detected (used by the CTest smoke). The timed run above used the build from
  before that change (check word, order and accounting verified).
- Engineering report (docs/ENGINEERING_REPORT.md) updated with these results. Remaining work
  is in "Open items" above; the owner reviews the branch.

### 2026-12-07 ~13:00 UTC
- Owner asked to push the specs. Committed 14 redistributable documents to specs/reference/
  with a licence table and SHA-256 list. Excluded posix-syslog.html (IEEE/Open Group, all
  rights reserved) and ctf-1.8.3.html (no licence stated).
