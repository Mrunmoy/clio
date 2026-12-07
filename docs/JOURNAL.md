# Persistent journal

`clio::journal` (target `clio_journal`, depends on `clio::core` only) stores diagnostic records
(crash records, flight-recorder exports, important events) on non-volatile storage and recovers
them after power loss. It is a log-structured circular journal over the erase blocks of an
injected storage backend. It is not a filesystem and contains no flash or SD driver.

Header: `src/journal/include/clio/journal/journal.hpp`.

## Provenance

The journal generalises the SD-card crash ring of Elysium (`ms-os/fs/src/crash_dump_storage.cpp`,
same author, MIT). That design stores one header sector (magic, entry count, next slot, CRC)
followed by 31 one-sector entry slots, written with polled SDIO from the fault handler. Its
weaknesses, which this design addresses:

| Elysium crash ring | Consequence | Journal |
|--------------------|-------------|---------|
| One header sector holds the whole index | A single bad sector or torn header write loses the index of every entry | No central index: every block and every record is self-describing and found by scanning |
| Corrupt or unreadable header triggers automatic re-initialisation (also on a read error) | Boot after corruption overwrites the header and the valuable dumps become unreachable | `mount()` never writes; unknown content returns `status::not_formatted`; only `format()`/`clear()` destroy data |
| Entries have no CRC and no sequence number | Garbage or stale slots are returned as crash dumps; order after header loss is unknown | Header CRC, payload CRC and a 32-bit sequence per record; block sequence per block |
| Entry is written, then the header (two writes, no commit protocol) | A cut between them leaves entry and header inconsistent (entry lost or stale slot counted) | Each record carries its own commit marker programmed last; recovery rejects anything without it |
| Structs are `memcpy`d to the medium | Layout depends on the compiler and the target | Explicit little-endian byte layout below |
| CRC over a struct image with a polynomial chosen for the STM32 CRC unit | Not portable to host tools | IEEE CRC-32 (zlib), as in `docs/EVENT_FORMAT.md` |

The Elysium code was read for reference only; nothing was copied.

## Storage interface

```cpp
struct geometry { total_size, read_size, program_size, erase_size, erased_value,
                  erase_required, emergency_safe };
class storage {
    geometry geom();
    status read(addr, dst, n);      // addr, n multiples of read_size
    status program(addr, src, n);   // addr, n multiples of program_size
    status erase(block_addr);       // one erase block; only called if erase_required
    status sync();                  // barrier: earlier programs are on the medium
};
```

Requirements: `program_size % read_size == 0`, `erase_size % program_size == 0`,
`total_size % erase_size == 0`, at least two blocks. For a block device (SD, eMMC, FRAM) set
`erase_required = false`, `program_size` = sector size, and choose `erase_size` (the journal's
block) as a multiple of the sector. The journal issues only aligned operations, programs every
NOR program unit at most once between erases, and never needs a 0 -> 1 bit transition.

## Layout (normative)

All integers little-endian. `P` = program size. `align(x)` rounds up to a multiple of `P`.

### Block (one erase block)

| Offset | Size | Field |
|--------|------|-------|
| 0  | 4 | magic `0x424A4C43` (bytes `C L J B`) |
| 4  | 2 | layout version = 1 |
| 6  | 2 | header size = 32 |
| 8  | 4 | journal id (non-zero) |
| 12 | 4 | block sequence (increments for every block opened) |
| 16 | 4 | sequence of the first record in this block |
| 20 | 4 | erase size |
| 24 | 4 | program size |
| 28 | 4 | CRC-32 of bytes 0..27 |

The header occupies `align(32)` bytes; records follow.

### Record

| Offset | Size | Field |
|--------|------|-------|
| 0  | 4 | magic `0x524A4C43` (`C L J R`) |
| 4  | 4 | payload length L (1 .. max_payload) |
| 8  | 4 | record sequence |
| 12 | 4 | block sequence of the containing block |
| 16 | 4 | CRC-32 of the payload, seeded with the journal id |
| 20 | 4 | CRC-32 of bytes 0..19, seeded with the journal id |
| 24 | L | payload, then zero padding to `align(24 + L)` |
| `align(24+L)` | 8 | commit marker: magic `0x434A4C43` (`C L J C`), then bitwise NOT of the header CRC |

The marker occupies `align(8)` bytes. Record footprint = `align(24 + L) + align(8)`.
`max_payload = erase_size - align(32) - align(8) - 24`. "Seeded" = `zlib.crc32(data, seed)`.

## Write protocol

1. If the record does not fit in the current block, open the next block (round robin): erase it
   (flash) or overwrite it entirely with `erased_value` (block device), then program the block
   header. This is the only point where old data is destroyed: the journal has wrapped into its
   oldest block.
2. Program record header + payload + padding.
3. Program the commit marker.
4. `append()` returns ok: the record is **written**. `sync()` returning ok makes every written
   record **durable** (`stats::durable_sequence`). Accepted = passed validation.

Sequence numbers are never reused: a record whose write failed consumes its number.

## Recovery (`mount()`)

1. Read every block header (bounded: one read per block). A header is valid if magic, version,
   size, CRC, journal id and geometry fields match. Headers from another journal id are foreign.
2. No valid header: return `status::not_formatted` without writing. With
   `config::erased_is_empty`, a partition that reads entirely as `erased_value` mounts as an empty
   journal instead (opt-in, so blank media is never confused with a lost journal by default).
3. The newest block is the valid one with the highest block sequence. Walk its records from the
   first slot. A record header is trusted if magic, header CRC, block sequence, length range, fit
   in the block and `sequence == expected` hold; the walk then advances by the record's footprint
   even if its payload CRC or commit marker is bad (that record is **incomplete** and never
   returned). An all-erased header slot ends the walk (clean); anything else ends it (invalid).
4. Appending resumes after the last trusted record only if the rest of the block reads erased.
   Otherwise (torn header, partially programmed bytes, stale data) the block is **sealed** and the
   next append opens a new block. Nothing is reprogrammed.

Enumeration (`for_each`, oldest to newest): visit blocks `newest - k` for `k = n-1 .. 0`, accepting
a block only if its header is valid and carries block sequence `newest_seq - k`; walk each with the
rules above and return complete records only. A corrupt block header loses that block's records
only; a corrupt record loses that record (or, if its header is corrupt, the rest of that block).
Sequence discontinuities are reported as `gaps`.

Retention: `max_blocks` limits the blocks used; `max_records` limits enumeration to the newest N
records (older ones are reclaimed when their block is reused). Guaranteed retention after any
single interruption: every record in the newest `n - 2` complete blocks plus the current block.

`export_capture()` writes `CLIOCAP1` and one frame per record (`docs/EVENT_FORMAT.md`, Framing),
so exported Clio records open in the host tools. `clear()` wipes every block and continues the
record and block sequences.

## Emergency path

`append_emergency()` exists for a fault handler that must persist directly. It returns
`status::unsupported` unless the backend declares `emergency_safe` (polled, bounded operations
usable with interrupts masked), `status::busy` if it interrupted another operation (`append()`,
`sync()`, `format()`, `clear()`, `mount()`) on the same journal, and `status::no_space` when the
current block is full (regardless of `erase_required`), because it never erases or wipes a block in
fault context. It syncs before returning.

Preferred design: in the fault handler freeze the flight recorder in retained RAM
(`freeze_from_fault`), reset, and after reboot export the recovered region into the journal from
task context. That keeps slow, failure-prone storage I/O out of the fault path. This preference
depends on RAM surviving the reset in question (see `docs/FLIGHT_RECORDER.md`); RAM never survives
power loss.

## Integrity, not authenticity

CRC-32 detects accidental corruption (torn writes, bit flips, stale data). It is not
authentication: anyone able to write the medium can forge records with valid CRCs. Use a MAC or
signature in the payload if records must be trusted.

## Limitations

- One writer; the journal is not thread-safe. Calls other than `append_emergency()` may block as
  long as the backend does.
- Block sequences use modular 32-bit serial-number comparison (`static_cast<int32_t>(a - b) > 0`),
  so wraparound across `0xFFFFFFFF -> 0` is handled as long as the span of live block sequences is
  less than $2^{31}$ (`nblocks < 2^31`). Record sequences are 32-bit unsigned and wrap modulo
  $2^{32}$.
- Wear levelling is round robin over the blocks used; no bad-block management (raw NAND needs a
  layer below).
- On a block device every record uses at least two program units (record and marker), e.g. 1 KiB
  per record with 512-byte sectors, and opening a block rewrites the whole block.
- SD cards can reorder or lose cached writes; durability relies on the backend's `sync()` being a
  real barrier (cache flush command).

## Tests

`src/journal/tests/` (GoogleTest, `clio_journal_tests`), with `sim_storage.hpp`: a RAM simulator
of NOR flash (erase granularity, program granularity, 1 -> 0 programming only, single program per
unit, wear counts) and of an SD-like block device (512-byte sectors, no erase, volatile write
cache flushed in order or in reverse, optional eviction). Faults: power cut after N media bytes
(the byte at the cut is partially programmed), power cut during the Nth erase with K bytes erased
from the start or the end, bit flips. Any 0 -> 1 program, double program or misaligned access is
counted as a violation and must be zero.

Power-cut campaigns: for every cut point of a scripted, wrapping workload (appends with a sync
every three records), cut power, remount, and check against an independent model of acknowledged
and durable records that every returned record is byte-identical to a submitted payload (never
incomplete), order and sequences are strictly increasing, the newest G durable records are all
present (G derived from geometry only: `(blocks - 2) * floor((erase_size - header) /
max_footprint) - 1`), and that the journal appends again and survives another remount. Counts from
the last run are listed in the agent report and printed by the tests (`[ campaign ]` lines).
