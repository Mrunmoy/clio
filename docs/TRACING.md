# Tracing (`clio::trace`)

Target `clio_trace` (`clio::trace`), depends on `clio::log` and `clio::core`. Records are Trace
records (`docs/EVENT_FORMAT.md`, kind 4) produced with `clio::log::logger::emit` into the logger's
ring. Headers: `<clio/trace.hpp>` (macros), `<clio/trace/tracer.hpp>` (runtime),
`<clio/trace/hooks.hpp>` (scheduler and driver hooks).

## Instrumentation macros

| macro | record(s) | arguments after `u op` |
|---|---|---|
| `CLIO_TRACE_SCOPE("name")` | op 1 at construction, op 2 at end of block | `u span_id, u parent` / `u span_id` |
| `CLIO_TRACE_BEGIN("name")` / `CLIO_TRACE_END("name")` | op 1 / op 2 | as above |
| `CLIO_TRACE_INSTANT("name", args...)` | op 3 | user arguments |
| `CLIO_TRACE_COUNTER("name", value)` | op 4 | `i value` |
| `CLIO_TRACE_ASYNC_BEGIN("name", id)` / `..._END` | op 5 / op 6 | `u correlation_id` |

Each has an `_M(module, ...)` form. Names are string literals. `CLIO_TRACE(...)` is the TRACE-level
*log* macro from `<clio/log.hpp>`; tracing macros all start with `CLIO_TRACE_`.

### Selection and elimination

A call site is compiled in when `CLIO_ENABLE && CLIO_ENABLE_TRACING` and the module's tracing
flag is set: `CLIO_MOD_TRACE_<mod>` for registered modules (`clio_register_module(... TRACE ON)`),
`CLIO_DEFAULT_TRACE` for unregistered ones. `CLIO_TRACE_ENABLED(mod)` is the compile-time query.

Compiled out, every macro expands to `((void)0)`: `CLIO_TRACE_SCOPE` declares no object, nothing
reads a timestamp, arguments are not evaluated (with `CLIO_DISABLED_TYPECHECK=1` they are
type-checked inside an unevaluated `sizeof`), and no string or dictionary entry is emitted.
Tests: `TraceDisabled.*` (arguments not evaluated, global switch off), `TraceTest.CompiledOutModule
EvaluatesNothing` (module registered with `TRACE OFF`), and the CTest
`clio_trace_elimination_strings`, which scans the object files of compiled-out translation units
for the trace point names and fails if any is present (with a positive control object that must
contain them).

Compiled in, a call site checks the runtime switch `clio::trace::set_enabled()` first; when it is
off no argument is evaluated and no clock is read.

### Identities and dictionary entries

Trace records carry level 0 (TRACE) in the header; the event id follows `docs/EVENT_FORMAT.md`
with kind 4, level 0, the module, the trace point name and the signature **of the record emitted
by that call site**, `u op` included:

| site | signature | fields |
|---|---|---|
| span begin (`SCOPE`, `BEGIN`) | `uuu` | `op,span_id,parent_span_id` |
| span end (`SCOPE`, `END`) | `uu` | `op,span_id` |
| instant | `u` + user signature | `op,` + argument text |
| counter | `ui` | `op,value` |
| async begin / end | `uu` | `op,correlation_id` |

`CLIO_TRACE_SCOPE` therefore emits two dictionary entries (begin and end) and its two records have
different event ids; tools pair them by `span_id`, not by event id.

## Spans

- Span ids are 32-bit, allocated from one atomic counter, never 0 (0 = no parent). They are unique
  per session while fewer than 2^32 - 1 spans are created during the lifetime of an open span.
- The parent of a synchronous span is the innermost open span **of the same execution context**.
  Contexts are identified through `set_context_source()`: tasks by `context_id()`, interrupts by
  `(core_id, interrupt_id)` when `in_interrupt()` is true, so an ISR span is never the child of the
  task it preempted. Without a context source every caller shares one context, which is correct
  only for single-threaded use.
- Open spans are tracked in `CLIO_MAX_TRACE_CONTEXTS` slots (one per context with at least one
  open span; a slot is released when its stack empties), each with a stack of
  `CLIO_TRACE_MAX_DEPTH` (default 8) frames. When no slot is free or the stack is full the span is
  **not started**: neither begin nor end is emitted (no incomplete span is created) and
  `trace_stats::context_overflow` / `depth_overflow` count it.
- `CLIO_TRACE_END("name")` closes the innermost open span only if it was opened by
  `CLIO_TRACE_BEGIN` with the same module and name; otherwise it is ignored and counted in
  `unmatched_end`. A `CLIO_TRACE_SCOPE` that ends while manual spans opened inside it are still
  open closes them from the stack (counted as unmatched; no end record is invented for them).
- A scope started while tracing was enabled always emits its end, even if tracing was disabled in
  between. Manual BEGIN/END pairs are not protected that way: toggling the switch between them
  leaves an incomplete span (begin without end) that tools show as open-ended.
- Spans that start in one context and end in another must use the async macros with an explicit
  correlation id (`clio::trace::next_correlation_id()` or any application id).

## Scheduler, interrupt and driver hooks

Clio does not own the scheduler. `<clio/trace/hooks.hpp>` provides plain functions an RTOS port or
driver calls from its own hook points; each emits one record under a fixed trace point of module
`clio` whose dictionary entry is compiled into the library:

| function | op | arguments |
|---|---|---|
| `task_switch_in(task)` | 16 | `u task_id` |
| `task_switch_out(task, reason)` | 17 | `u task_id, u reason` (`switch_reason`: 0 preempted, 1 blocked, 2 yielded, 3 suspended, 4 deleted, 5 other) |
| `task_create(task, name, prio)` | 18 | `u task_id, s name, u priority` |
| `task_delete(task)` | 19 | `u task_id` |
| `isr_enter(irq)` / `isr_exit(irq)` | 20 / 21 | `u irq` |
| `block(task, obj)` / `wakeup(task, obj)` | 22 / 23 | `u task_id, u object_id` |
| `lock_acquire(obj)` / `lock_release(obj)` | 24 / 25 | `u object_id` |
| `queue_send(obj, depth)` / `queue_receive(obj, depth)` | 26 / 27 | `u object_id, u depth` |
| `dma_submit(ch, corr, bytes)` | 28 | `u channel, u correlation_id, u bytes` |
| `dma_complete(ch, corr, status)` | 29 | `u channel, u correlation_id, u status` |
| `timer_expire(id)` | 30 | `u timer_id` |
| `state_change(machine, state)` | 31 | `u machine_id, u state` |
| `deferred_run(work)` | 32 | `u work_id` |

`isr_enter`/`isr_exit` keep a per-core nesting depth (`isr_nesting(core)`, cores below
`CLIO_TRACE_MAX_CORES`, default 4) even while tracing is disabled at runtime, so the depth stays
right across toggles; an exit without enter is still recorded and counted in `isr_unbalanced`.
Typical port glue (FreeRTOS): `#define traceTASK_SWITCHED_IN() clio::trace::hooks::task_switch_in(
uxTaskGetTaskNumber(pxCurrentTCB))`, with a `context_source` whose `context_id` returns the same
number. Hooks become empty functions when the library is built with tracing compiled out; a port
that wants zero call overhead wraps its calls in `#if CLIO_ENABLE_TRACING`.

## Context safety and platform notes

- Macros, `scope`, hooks, `next_span_id()`, `set_enabled()`: task and ISR context, lock-free, no
  allocation, no blocking. The per-context stack is written only by its owner; preempting contexts
  use their own slots.
- `install()`, `set_context_source()`, `set_id_lock()`: configuration, before instrumentation runs.
  `reset()`: re-initialisation and tests only.
- ARMv6-M (Cortex-M0/M0+) has no compare-and-swap: the tracer then allocates ids and claims slots
  inside the critical section given to `set_id_lock()`. The logger and `clio::core`
  (`saturating_increment`) still use read-modify-write atomics, so a Cortex-M0 build currently
  needs `__atomic_*` helper functions from the platform (not provided by newlib or picolibc).
- Records go to the logger set with `clio::trace::install()`, or to `clio::log::installed()`
  when none is set. Without any logger the record is counted in `trace_stats::no_logger`; a
  record the logger rejects (ring full) is counted in `emit_failed`.

## Configuration

| macro | default | meaning |
|---|---|---|
| `CLIO_MAX_TRACE_CONTEXTS` | 16 | contexts with open synchronous spans at the same time |
| `CLIO_TRACE_MAX_DEPTH` | 8 | open synchronous spans per context |
| `CLIO_TRACE_MAX_CORES` | 4 | cores with interrupt nesting tracking |
