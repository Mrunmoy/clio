# Buffering

The ring between call sites and sinks is `clio::buffer::mpsc_ring`
(src/buffer/include/clio/buffer/ring.hpp, header-only). This document is its contract.

## Model

- **Memory**: caller-owned, 4-byte aligned, power-of-two capacity from 64 bytes to 1 GiB.
  `init()` zeroes it. Place it wherever suits the system (DTCM, uncached SRAM, a noinit
  section).
- **Producers**: any number of threads, tasks, interrupt handlers or cores. Each record is
  `reserve()` → write exactly the reserved bytes → `commit()` (or `abort()`).
- **Consumer**: exactly one. `peek()` returns the oldest committed record; `pop()` releases it.
  The dispatcher (`clio::sinks::dispatcher::drain`) is the normal consumer.

## Guarantees

- A record is visible to the consumer only after `commit()`. Reserved, partially written and
  aborted records are never delivered.
- Records are delivered in reservation order.
- **Reservation lifetime and ownership.** `reservation` is **move-only** (copy construction and
  copy assignment are deleted; moving zeroes the source handle) and bound to its owning
  `mpsc_ring` (`reservation::owner`). Both `commit(reservation&)` and `abort(reservation&)`
  **consume** the reservation token, clearing it so it cannot be committed or aborted twice.
  - Passing an empty, moved-from, or already-consumed reservation returns
    `status::invalid_argument`.
  - Cross-ring misuse (`ring_b.commit(r_from_a)` or `ring_b.abort(r_from_a)`) is rejected with
    `status::invalid_argument` without modifying `ring_b` or consuming `r_from_a`.
  - Every non-pad slot carries an 8-byte header (`uint32_t meta`, `uint32_t gen`) with a
    **32-bit monotonic non-zero generation** (`gen`, plus its low 8 bits in `meta`). Even if an
    unconsumed reservation survives `recover_stalled()` or `recover_all()` across 32, 127, 256,
    or millions of ring wraps (up to $2^{32} - 1$ reservations), a late `commit()` or `abort()`
    is deterministically rejected with `status::no_space` without touching any newer slot at the
    same offset. `recover_all()` intentionally preserves the monotonic generation counter.
- **Producer progress: lock-free vs wait-free vs bounded-retry.** `reserve()`, `commit()`, and
  `abort()` never block on locks and never allocate.
  - With `ring_config::cs == nullptr` (lock-free multi-core mode), `reserve()` is
    **lock-free with bounded retries**, not wait-free: a producer retries its `m_head` CAS up to
    `detail::k_max_cas_attempts` times while competing producers win, then drops the record as
    `dropped_no_space` rather than spinning without bound. On a single core without `cs`, retries
    are also bounded by interrupt nesting depth.
  - With `ring_config::cs != nullptr` (single-core / RTOS / ISR-preemptible mode), `reserve()`
    brackets the `m_head` CAS and the `k_pad`/`k_reserved` slot-header writes inside
    `cs->enter()` / `cs->exit()`, guaranteeing constant-time, unpreemptible reservation setup.
- **Overflow policy: drop newest.** When there is no room the new record is rejected and
  counted (`dropped_no_space`); records already in the ring are never overwritten. Records
  larger than the ring's `max_payload()` are rejected and counted (`dropped_too_large`).
- **Priority reserve.** `init(mem, cap, priority_reserve)` (or `ring_config{priority_reserve, cs}`)
  keeps the last `priority_reserve` bytes for high-priority reservations. The logger marks
  records at or above `set_priority_level()` (default ERROR) as high priority, so errors still
  get through when chatter fills the ring.
- **Stalled and abandoned producers.** A reservation that is never committed holds back later
  records.
  - **After `reserve()` returns (`k_reserved` state):** if the platform knows the owning producer
    can no longer run (deleted task, reset core), the consumer calls `recover_stalled()`. That
    single slot is atomically transitioned from `k_reserved` to `k_discarded` and counted
    (`abandoned`), unblocking all subsequent committed records without losing them. Any late
    `commit()` or `abort()` on that handle returns `status::no_space`.
  - **Inside `reserve()` (`k_empty` window):** in lock-free multi-core mode (`cs == nullptr`),
    there is a narrow 2-instruction window between advancing `m_head` (`cas_reserve`) and storing
    the `k_reserved` header. If a producer is asynchronously terminated in that window (for
    example `SIGKILL` or an abrupt single-core reset on an SMP system), the slot header remains
    `k_empty` and its length is unknown, so `recover_stalled()` cannot skip it and returns
    `false`; recovery requires calling `recover_all()` after global producer/consumer quiescence
    (which discards buffered records, resets indices, and preserves the monotonic generation).
    When `ring_config::cs` is configured on single-core/RTOS/ISR-preemptible targets, `reserve()`
    executes the entire `m_head` advance and header write inside the critical section, eliminating
    the `k_empty` window.
- **Corruption.** If a slot header is inconsistent with the ring geometry (memory overwritten
  from outside), the consumer stops and `corrupt()` returns true instead of reading out of
  bounds. Calling `recover_all()` (when quiescent) or `init()` clears the corruption state.

## Accounting

Every record attempted by a logger ends in exactly one of: delivered to the dispatcher,
`logger_stats::dropped` (ring full or rejected), or no logger installed
(`dropped_without_logger()`). Sinks count their own drops and failures. The dispatcher turns
these counters into in-band loss records, and `clio analyse` reconciles sequence gaps against
them. The soak runner (tools/soak) checks `attempted == emitted + dropped` and
`delivered == emitted` exactly, with per-producer ordering and a check word on every record.

## Sizing

Rough rule: capacity ≥ (peak record rate × record size × longest drain gap) + priority reserve.
Records are the 16-byte header, optional fields (timestamp 9, context 4, core 1 bytes), and
arguments (1 tag byte + 1-10 bytes per integer, length + bytes for strings), plus an 8-byte slot
header (`meta` + 32-bit `gen`), rounded up to 4 bytes. `ring_stats::high_water` reports the peak
use; size from measurements, not guesses.

## Other buffers

- **Flight recorder**: its own region, overwrite-oldest or drop-newest, self-describing so it
  can be decoded after a reset (FLIGHT_RECORDER.md).
- **Journal**: persistent, power-loss safe, on flash or block storage (JOURNAL.md).
- **Sink staging**: stream and memory sinks copy framed records into caller-provided staging
  memory; `frame_queue` holds frames for transports that complete asynchronously (SINKS.md).
