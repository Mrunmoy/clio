# Profiling (`clio::profile`)

Targets:

- `clio_profile` (`clio::profile`): profiler, `CLIO_PROFILE_SCOPE`, periodic-task monitor, CPU
  utilisation estimator, and the header-only DWT / PMCCNTR adapters. Depends only on `clio::core`.
- `clio_profile_export` (`clio::profile_export`): Profile records (`docs/EVENT_FORMAT.md`, kind 9)
  through a logger. Optional.
- `clio_profile_host` (`clio::profile_host`, hosted builds only): `std::chrono::steady_clock`
  clock source.

## Scoped timing

```cpp
clio::profile::scope_entry table[32];   // aggregates, caller-owned
clio::profile::frame stack[8];          // open activations, caller-owned
clio::profile::profiler prof;
prof.init(table, 32, stack, 8, &cycle_clock);
clio::profile::install(&prof);          // or set_resolver(fn, ctx) for one profiler per task

void filter_block()
{
    CLIO_PROFILE_SCOPE("filter_block");
}
```

Per scope the profiler aggregates `calls`, `inclusive`, `exclusive` and `max_inclusive` ticks.

- Inclusive time of an activation = time from enter to exit minus excluded time (below).
- Exclusive time = inclusive time minus the inclusive time of directly nested activations.
- Recursion: `inclusive` totals count a scope once per outermost activation (re-entries are not
  added again, so the total is never larger than wall time); `calls` and `exclusive` count every
  activation; `max_inclusive` is the longest single activation.
- The sum of `exclusive` over all scopes equals the inclusive time of the root activations
  (verified by a randomized test against a brute-force tick model).
- Table full: the activation is not attributed to a scope but stays transparent (its own time
  goes to the parent's exclusive time, its children are still measured). Stack full: the
  activation and anything nested in it are not measured; their time stays in the enclosing
  activation. Both are counted (`profiler_stats`), and `enter()`/`exit()` stay paired.

Ticks come from the injected `clock_source`. Differences are taken modulo
`2^domain.counter_bits`, so 32-bit cycle counters work as long as each single activation is
shorter than one wrap period; totals are 64-bit and saturate.

`CLIO_PROFILE_SCOPE` follows the usual selection (`CLIO_ENABLE && CLIO_ENABLE_PROFILING`, then
`CLIO_MOD_PROFILE_<mod>` / `CLIO_DEFAULT_PROFILE`): compiled out it expands to `((void)0)` (no
object, no clock read, no string). Compiled in, it emits a dictionary entry (kind 9, level 2,
signature `uuuuu`) whose id is the scope identity, and reads no clock when profiling is disabled
at runtime (`set_enabled(false)`) or no profiler is found for the calling context.

## Interrupted execution

Approach: explicit exclusion hooks. The interrupt prologue/epilogue (or the context-switch
handler, when the task is switched out) of the interrupted context calls
`profiler::exclude_begin()` / `exclude_end()` on that context's profiler. Only the outermost
exclusion measures time (nesting is counted). The excluded time is subtracted from the inclusive
and exclusive time of every scope open at the time. ISR work itself can be profiled with a
separate profiler owned by the interrupt context of that core.

The owner reads the excluded total lock-free: it is published by the excluding context through a
generation counter (`split64`), and `enter()`/`exit()` re-read it around the clock read so an
interrupt that ends between the two reads is never attributed to the wrong side. This works on
ARMv6-M as well (no read-modify-write atomics are used).

Assumptions: exclusions are only reported by contexts that preempt the owner on the same core,
and the owner does not run while an exclusion is open. Profiler aggregates are read with
`read()`/`find()` from the owner, or while the owner is not running.

## Periodic tasks: deadlines and jitter

`periodic_monitor::init(period, deadline)`, then `release(now)` at each job release (or start) and
`complete(now)` when the job finishes:

- response time = completion - release; `deadline_misses` counts responses longer than the
  relative deadline, plus jobs abandoned by a new release after their deadline;
- `overruns` counts releases that arrive while the previous job is still open;
- release jitter = |release interval - period| per release: `max_jitter`, `jitter_sum` /
  `jitter_samples` (mean), `min_interval`, `max_interval`.

## CPU utilisation

`utilisation` estimates the busy share per window from idle-time accounting:
`idle_enter(now)` / `idle_exit(now)` from the idle path, optional `interrupt_enter/exit(now)` to
take interrupt time out of idle, and `sample(now, busy_ppm)` (parts per million, starts a new
window). Documented assumptions:

1. Idle enter/exit are reported where the idle task really starts and stops running (normally the
   scheduler's switch hooks for the idle task, or around WFI/WFE in a bare-metal loop).
2. Interrupts taken while idle count as idle unless reported through the interrupt hooks.
3. The clock keeps running in the sleep states used by the idle path. DWT CYCCNT stops when the
   core clock is gated, which would make idle time vanish and inflate utilisation; use a timer
   that runs in sleep.
4. One estimator per core.
5. Calls from different contexts are serialised by the optional `critical_section` given to
   `init()`; without one, all calls must come from contexts that do not preempt each other
   mid-call (for example scheduler hooks running with interrupts masked).

## Hardware counters

Injected as a `clock_source`. Optional header-only adapters, compiled only for matching
architectures (elsewhere the headers are empty and the `CLIO_PROFILE_HAS_*` macro is 0):

- `<clio/profile/dwt_cyccnt.hpp>`, ARMv7-M / ARMv8-M Mainline (`CLIO_PROFILE_HAS_DWT`):
  DEMCR `0xE000EDFC` (TRCENA bit 24), DWT_CTRL `0xE0001000` (CYCCNTENA bit 0, NOCYCCNT bit 25),
  DWT_CYCCNT `0xE0001004`, DWT_LAR `0xE0001FB0` (key `0xC5ACCE55`), DWT_LSR `0xE0001FB4` (SLI bit 0,
  SLK bit 1). `enable()` sets TRCENA, unlocks the DWT when the software lock is implemented and
  set (some Cortex-M7 parts), refuses when NOCYCCNT is set, resets and enables CYCCNT. Not present
  on Cortex-M0/M0+ (ARMv6-M). 32-bit, privileged access.
- `<clio/profile/pmccntr.hpp>`, ARMv7-A (`CLIO_PROFILE_HAS_PMCCNTR`): PMCR (c9,c12,0: E, C, D
  bits), PMCNTENSET (c9,c12,1 bit 31), PMOVSR (c9,c12,3), PMCCNTR (c9,c13,0), PMUSERENR (c9,c14,0
  EN). `enable()` and `enable_user_access()` must run at PL1; user-mode reads trap unless
  privileged code set PMUSERENR.EN (Linux leaves it clear by default).
- `<clio/profile/host_clock.hpp>` (hosted target): nanoseconds from `std::chrono::steady_clock`.

The DWT and PMCCNTR adapters were compiled with `arm-none-eabi-g++` for Cortex-M4/M7/M33 and
Cortex-A7/A9 (and checked to compile to nothing for Cortex-M0+ and the host). They have **not**
been run on hardware or under emulation.

## Export

`clio::profile::export_all(logger, profiler)` emits one Profile record per measured scope:
`u scope_id, u calls, u inclusive_ticks, u exclusive_ticks, u max_inclusive_ticks`, where
`scope_id` and the header event id are both the scope identity, and the header level is 2. Ticks
are in the profiler clock's domain. Call it from the owning context so the logger stamps the
record with that context's id.
