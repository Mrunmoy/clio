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
- `reserve()`/`commit()` never block and never allocate. With the default lock-free sync they
  are lock-free (a producer may retry its CAS while others win), not wait-free. On one core the
  retries are bounded by interrupt nesting depth.
- **Overflow policy: drop newest.** When there is no room the new record is rejected and
  counted (`dropped_no_space`); records already in the ring are never overwritten. Records
  larger than the ring's `max_payload()` are rejected and counted (`dropped_too_large`).
- **Priority reserve.** `init(mem, cap, priority_reserve)` keeps the last `priority_reserve`
  bytes for high-priority reservations. The logger marks records at or above
  `set_priority_level()` (default ERROR) as high priority, so errors still get through when
  chatter fills the ring.
- **Stalled producers.** A reservation that is never committed holds back later records. If
  the platform knows its owner is gone (task deleted, core reset), the consumer calls
  `recover_stalled()`; the reservation is discarded and counted (`abandoned`), and a late
  `commit()` returns `no_space`.
- **Corruption.** If a slot header is inconsistent with the ring geometry (memory overwritten
  from outside), the consumer stops and `corrupt()` returns true instead of reading out of
  bounds.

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
arguments (1 tag byte + 1-10 bytes per integer, length + bytes for strings), plus a 4-byte slot
header, rounded up to 4 bytes. `ring_stats::high_water` reports the peak use; size from
measurements, not guesses.

## Other buffers

- **Flight recorder**: its own region, overwrite-oldest or drop-newest, self-describing so it
  can be decoded after a reset (FLIGHT_RECORDER.md).
- **Journal**: persistent, power-loss safe, on flash or block storage (JOURNAL.md).
- **Sink staging**: stream and memory sinks copy framed records into caller-provided staging
  memory; `frame_queue` holds frames for transports that complete asynchronously (SINKS.md).
