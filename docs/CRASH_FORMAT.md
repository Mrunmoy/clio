# Clio crash record format, version 1

Normative description of the binary crash record written by `clio::crash` (device writer and
parser: `src/crash/record.cpp`). The record is self-contained: it can live in an emergency store
slot, be sent as the payload of a wire record of kind 8 (`crash`, see `docs/EVENT_FORMAT.md`), or be
transported as hex text between `=== CRASH RECORD BEGIN ===` and `=== CRASH RECORD END ===`.

## Base layout (shared contract)

The following section is the shared base layout, reproduced verbatim.

All little-endian. Fixed 16-byte header then TLV sections then a CRC32 trailer.

```
0  4  magic "CLCR"
4  1  version = 1
5  1  arch: 1 armv6-m, 2 armv7-m (M3), 3 armv7e-m (M4/M7), 4 armv7-a (A9), 5 aarch64,
          6 x86_64, 7 host simulation
6  1  fault kind: 0 unknown, 1 hardfault, 2 memmanage, 3 busfault, 4 usagefault, 5 data abort,
          6 prefetch abort, 7 undefined instruction, 8 nmi, 9 posix signal, 10 assertion,
          11 watchdog, 12 software request, 13 secure fault, 14 serror/sync exception (aarch64)
7  1  flags: bit0 frame_valid, bit1 fpu_frame, bit2 nested, bit3 stack_overflow_suspected,
          bit4 sp_in_bounds, bit5 timestamp_valid, bit6 snapshot_truncated, bit7 registers_partial
8  2  total length including header and CRC trailer
10 1  core id
11 1  reserved (0)
12 4  crash sequence number (per emergency store)
16 .. TLV sections: u8 type, u16 length, value
.. 4  CRC-32 (IEEE, zlib) over all preceding bytes
```

TLV types:
- 1 core registers: repeated (u8 register id, u64 value). Register ids per arch are defined in
  docs/CRASH_FORMAT.md (written by the crash agent). armv7-m ids: 0-12 r0..r12, 13 sp (pre-exception
  SP), 14 lr, 15 pc, 16 xpsr, 17 msp, 18 psp, 19 exc_return, 20 control, 21 primask, 22 basepri,
  23 faultmask. armv7-a: 0-12 r0..r12, 13 sp, 14 lr, 15 pc, 16 cpsr, 17 spsr. aarch64: 0-30 x0..x30,
  31 sp, 32 pc, 33 pstate, 34 esr_el1, 35 far_el1. x86_64/host: arch-specific, documented.
- 2 fault status registers: repeated (u8 id, u32 value). armv7-m ids: 1 CFSR, 2 HFSR, 3 MMFAR,
  4 BFAR, 5 AFSR, 6 SHCSR, 7 ABFSR (M7), 8 SFSR, 9 SFAR. armv7-a: 1 DFSR, 2 IFSR, 3 DFAR, 4 IFAR.
- 3 build id: raw bytes (GNU build-id or application-supplied, <= 32 bytes)
- 4 time: u64 boot id, u64 timestamp ticks, u8 clock domain
- 5 context: u32 context id, then up to 32 bytes UTF-8 name (length from TLV length)
- 6 stack bounds: u64 base, u64 limit, u64 sp
- 7 stack snapshot: u64 start address, then bytes
- 8 fault address: u64 address, u8 source (1 MMFAR, 2 BFAR, 3 DFAR, 4 IFAR, 5 FAR_EL1) — only
  emitted when the hardware marks the address valid
- 9 nested fault: u8 depth, u8 fault kind of the nested fault, u64 pc of nested fault
- 10 flight recorder: u32 frozen region sequence/snapshot id
- 11 note: UTF-8 text (assertion message, etc.)
Unknown TLV types must be skipped by readers using the length. Every length is bounds-checked.

## Reader rules

- A record is valid only if: size >= 20, magic `CLCR`, version 1 (other versions: `unsupported`),
  20 <= length <= available bytes, CRC matches, and the TLV area `[16, length - 4)` is exactly
  covered by TLVs whose lengths stay inside it. Bytes after `length` are ignored.
- Known TLV types have fixed or bounded lengths; a known TLV with a bad length makes the record
  malformed:

| type | length rule |
|------|-------------|
| 1 registers | multiple of 9 |
| 2 fault status | multiple of 5 |
| 3 build id | <= 32 |
| 4 time | = 17 |
| 5 context | 4 .. 36 |
| 6 stack bounds | = 24 |
| 7 stack snapshot | >= 8 |
| 8 fault address | = 9 |
| 9 nested fault | = 10 |
| 10 flight recorder | = 4 |
| 11 note | any |
| other | any (skipped) |

- Unknown `arch`, `fault kind`, register ids, status ids and address sources are passed through
  unchanged; readers must not reject them.
- Header byte 11 (reserved) is written as 0 and ignored by readers.
- A TLV type may repeat. Writers emit at most one of each type except 8 (fault address), which
  appears once per valid address register.

## Header flag semantics

| bit | name | set when |
|-----|------|----------|
| 0 | frame_valid | the hardware exception frame was read through the allowlist and no stacking error was reported (Cortex-M), or the registers came directly from the entry stub (ARMv7-A, POSIX) |
| 1 | fpu_frame | Cortex-M EXC_RETURN[4] = 0: the extended (0x68-byte) frame was stacked |
| 2 | nested | a second fault occurred while this record was being captured; a TLV 9 is present |
| 3 | stack_overflow_suspected | MSTKERR/STKERR set, or SP below the stack base |
| 4 | sp_in_bounds | base <= SP <= limit for the bounds in TLV 6 |
| 5 | timestamp_valid | TLV 4 present |
| 6 | snapshot_truncated | the snapshot was shortened to fit the record (not set when it stops at the end of an allowlist region) |
| 7 | registers_partial | the stacked/banked registers could not be read, or TLV 1 did not fit |

## Register ids (TLV 1)

Values are u64; 32-bit architectures zero-extend.

### ARMv6-M, ARMv7-M, ARMv7E-M (arch 1, 2, 3)

| id | register | source |
|----|----------|--------|
| 0-3 | R0-R3 | stacked frame |
| 4-11 | R4-R11 | entry stub (callee-saved, live at exception entry) |
| 12 | R12 | stacked frame |
| 13 | SP | pre-exception SP: frame address + 0x20 (basic) or 0x68 (extended FP frame) + 4 if stacked xPSR[9] |
| 14 | LR | stacked frame |
| 15 | PC | stacked frame (return address; for precise faults the faulting instruction) |
| 16 | xPSR | stacked frame |
| 17 | MSP | value at exception entry |
| 18 | PSP | value at exception entry |
| 19 | EXC_RETURN | LR at exception entry |
| 20 | CONTROL | read in handler mode (SPSEL reads 0 there; EXC_RETURN[2] tells which SP the thread used) |
| 21 | PRIMASK | |
| 22 | BASEPRI | not present on ARMv6-M |
| 23 | FAULTMASK | not present on ARMv6-M |

Ids 0-3, 12-16 are absent when the frame is not valid (`registers_partial`).

### ARMv7-A (arch 4)

| id | register | source |
|----|----------|--------|
| 0-12 | R0-R12 | entry stub |
| 13 | SP | banked SP of the interrupted mode (USR/SYS share a bank) |
| 14 | LR | banked LR of the interrupted mode |
| 15 | PC | faulting instruction: LR_abt - 8 (data abort), LR_abt - 4 (prefetch abort), LR_und - 4 (ARM) / - 2 (Thumb) |
| 16 | CPSR | CPSR of the interrupted context (SPSR of the exception mode) |
| 17 | SPSR | SPSR of the interrupted mode; absent for USR/SYS |

### AArch64 (arch 5)

| id | register |
|----|----------|
| 0-30 | X0-X30 |
| 31 | SP |
| 32 | PC |
| 33 | PSTATE |
| 34 | ESR_EL1 |
| 35 | FAR_EL1 |

Only the POSIX adapter on AArch64 Linux writes arch 5 today (ids 0-33 from `ucontext_t`); there is
no bare-metal AArch64 adapter yet.

### x86_64 (arch 6)

DWARF register numbers: 0 RAX, 1 RDX, 2 RCX, 3 RBX, 4 RSI, 5 RDI, 6 RBP, 7 RSP, 8-15 R8-R15,
16 RIP, 49 RFLAGS.

### Host simulation (arch 7)

No architected registers; a POSIX build on an unsupported CPU writes no TLV 1 and sets
`registers_partial`.

## Fault status ids (TLV 2)

| arch | ids |
|------|-----|
| ARMv7-M / ARMv7E-M | 1 CFSR, 2 HFSR, 3 MMFAR, 4 BFAR, 5 AFSR, 6 SHCSR, 7 ABFSR (Cortex-M7 only), 8 SFSR, 9 SFAR (ARMv8-M, reserved) |
| ARMv6-M | none (the architecture has no fault status registers) |
| ARMv7-A | 1 DFSR, 2 IFSR, 3 DFAR, 4 IFAR |
| POSIX (x86_64, AArch64, host) | 1 si_signo, 2 si_code, 3 si_errno, 4 trap number (x86_64), 5 error code (x86_64) |

MMFAR, BFAR, DFAR and IFAR are recorded raw in TLV 2 even when not valid; a TLV 8 is written only
when the hardware marks the address valid (CFSR.MMARVALID, CFSR.BFARVALID; for ARMv7-A when the
DFSR/IFSR status is a synchronous fault that defines DFAR/IFAR, i.e. not 0x02 debug, 0x16/0x18
asynchronous, 0x14/0x1A implementation defined).

## Fault address sources (TLV 8)

1 MMFAR, 2 BFAR, 3 DFAR, 4 IFAR, 5 FAR_EL1, and Clio extension **6 si_addr**: POSIX
`siginfo_t::si_addr`, written only for kernel-generated (`si_code > 0`) SIGSEGV/SIGBUS. Readers that
predate source 6 must treat it as an unknown source.

## Other TLV conventions

- TLV 5 context: id from `context_source::context_id`; name optional (may be empty).
- TLV 6 stack bounds: `base` = lowest address, `limit` = one past the highest address of the
  faulting context's stack (from the OS hook, otherwise the allowlist region containing SP), `sp` =
  pre-exception SP.
- TLV 7 snapshot: starts at the exception frame (Cortex-M) or SP (ARMv7-A, POSIX) and extends
  upwards; only bytes inside one allowlist region are copied.
- TLV 9 nested fault: depth is 1 (Clio never records deeper nesting); `pc` is the nested fault's PC
  when known, else 0.
