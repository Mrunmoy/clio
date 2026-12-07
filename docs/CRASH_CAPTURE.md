# Crash capture (`clio::crash`)

`clio::crash` captures evidence of a fault (registers, fault status, a bounded stack snapshot,
context, time, build id) into retained memory, prints it through an injected polled character sink,
and calls an application callback. It does not halt, reset, kill tasks or restart anything: that
policy belongs to the application or OS, in the callback.

The binary record is specified in `docs/CRASH_FORMAT.md`. This document covers the component,
integration, the text dump, testing, and the provenance from Elysium.

## Targets and files

| Target | Contents | Depends on |
|--------|----------|------------|
| `clio_crash` (`clio::crash`) | record writer/parser, emergency store, capture engine, text output, decode tables, portable halves of the Cortex-M and ARMv7-A adapters | `clio::core` only |
| `clio_crash_arch` (`clio::crash_arch`) | entry stubs + SCB/CP15 reads; built only with `-DCLIO_CRASH_ARCH=armv7m\|armv6m\|armv7a` | `clio::crash` |
| `clio_crash_posix` (`clio::crash_posix`, hosted) | `sigaction` adapter, `write(2)` sink | `clio::crash` |

| Header | Purpose |
|--------|---------|
| `record.hpp` | format constants, `record_writer`, `validate()`, `parse(bytes_view, record_visitor&)`, `find_register/find_status` |
| `store.hpp` | `emergency_store` over caller-provided retained memory |
| `capture.hpp` | `fault_report`, `capture_config`, `install()`, `handle_fault()`, `capture_active()` |
| `memory.hpp` | `memory_region` / `region_list` allowlist |
| `output.hpp` | `emergency_output` (`put_char`, `flush`, budget), `write_text()`, `write_hex()` |
| `decode.hpp` | CFSR/HFSR/ABFSR bit tables, ARMv7-A short-descriptor FSR table, names |
| `cortex_m.hpp` | `cortex_m_entry`, `decode_cortex_m()`, `cortex_m_enable_fault_handlers()`, `clio_crash_cortex_m_handler` |
| `armv7a.hpp` | `armv7a_entry`, `decode_armv7a()`, `clio_crash_armv7a_{data_abort,prefetch_abort,undefined}` |
| `posix.hpp` | `posix::install_handlers()`, `decode_signal()`, `fd_sink` |

`CLIO_ENABLE_CRASH_CAPTURE=0` turns `handle_fault()` into `return false`; the format, store and
parser stay available (a host or bootloader can still read retained records).

## Context safety

| Function | Context |
|----------|---------|
| `handle_fault`, `capture_active`, `write_text`, `write_hex`, `record_writer::*`, `parse`, `validate` | any, including fault and signal handlers; no allocation, no locks, bounded loops |
| `emergency_store::claim/buffer/publish/next_sequence` | any; lock-free CAS (`std::atomic_ref`), PRIMASK-guarded on ARMv6-M |
| `emergency_store::attach` | boot, single-threaded, before faults are handled |
| `emergency_store::read/mark_persisted/clear` | task context; never blocks (`busy` on contention) |
| `install` | task context, before faults; the config object must outlive the installation |
| `posix::install_handlers` | thread context; registers the alternate stack for the calling thread only |

Callbacks in `capture_config` (`on_crash`, `stack_bounds`, `context_name`, `freeze_flight_recorder`,
`clock`, `context`) run in fault context and must not block or allocate.

## Integration (Cortex-M)

1. Retained memory: a NOLOAD section that startup neither loads nor zeroes.

   ```ld
   .noinit (NOLOAD) : { . = ALIGN(8); *(.noinit*) } > RAM
   ```
   ```cpp
   [[gnu::section(".noinit")]] alignas(8) std::uint8_t g_crash_mem[4096];
   ```
2. Vectors: HardFault, MemManage, BusFault, UsageFault (and optionally NMI) point at
   `clio_crash_cortex_m_handler`. Call `cortex_m_enable_fault_handlers(div0_trap, unaligned_trap)`
   so configurable faults are not escalated to HardFault.
3. Optional emergency stack: define `clio_crash_emergency_stack_bottom` / `_top` (8-byte aligned).
   When MSP lies outside that range the ARMv7-M stub switches to it before touching memory, so an
   MSP overflow does not fault again inside the handler. The ARMv6-M stub has no such switch.
4. At boot: `store.attach({g_crash_mem, ...}, &scan)`; persist and `clear()` any captured records;
   fill a `capture_config` (store, allowlist of RAM regions the handler may read, output, hooks,
   `on_crash`) and `install(&cfg)`.
5. `on_crash` returns `true` only after editing `report->frame` so that resuming is meaningful (for
   example an RTOS that redirects the stacked PC of a killed task); `false` makes the stub halt in
   a `wfi` loop. When `handle_fault()` returns `true`, the target glue clears sticky hardware fault
   status registers before returning (`CFSR`/`HFSR` W1C and Cortex-M7 `ABFSR` on Cortex-M;
   `DFSR`/`IFSR` on Cortex-A9) so a recovered fault does not masquerade as a live fault later.
   Typical policies: reset (`AIRCR.SYSRESETREQ`), kill the task, or halt for a debugger.
6. **MPU (`HFNMIENA=0`)**: When enabling the Cortex-M MPU, leave `MPU_CTRL.HFNMIENA = 0` (matching
   Elysium's `mpu.cpp`) so the MPU is disabled during HardFault and NMI; otherwise a restrictive
   region map can fault the crash handler itself while accessing retained RAM or the polled UART.
7. **D-cache cleaning**: On targets with a write-back D-cache (e.g. Cortex-M7, Cortex-A9), either
   place the retained `emergency_store` in a non-cacheable / write-through MPU/MMU region, or clean
   the store's address range to the Point of Coherency inside `on_crash` before requesting a warm
   reset so the published record is committed to RAM.

ARMv7-A: point the undefined, prefetch-abort and data-abort vectors at the three stubs; startup
must give ABT and UND modes their own stacks (>= 1.5 KiB, 8-byte aligned). The stubs never write
to the faulting stack. On resume they clear `DFSR`/`IFSR` and return to `armv7a_entry::resume_pc`
with `entry.spsr`.

Stack budget: `handle_fault()` uses about 1 KiB (the `fault_report` is about 500 bytes; with no
free slot a 256-byte fallback record buffer is added).

## Capture sequence

1. Per-core depth counter (`fetch_add`). Depth 0: primary capture. Depth 1: nested fault, see
   below. Depth >= 2: return `false` immediately, no output, no callback.
2. Freeze the flight recorder (optional plain function pointer; no dependency on that module).
3. Claim a slot of this core (empty first, then the oldest persisted); never overwrite a captured
   record that has not been persisted. Without a slot the record goes to a stack buffer, is
   printed and handed to the callback with `store_status = no_space`.
4. Write header, registers, fault status, valid fault addresses, time, context, build id, stack
   bounds, flight recorder id, note, then a stack snapshot read only through the allowlist and
   bounded by `max_snapshot` and the space left. Each TLV becomes visible only when complete.
5. Seal (length + CRC), publish the slot (`capturing -> captured`), print the text dump (and the
   hex record if `print_hex`), call `on_crash`.

Nested fault: a fault during steps 2-5 re-enters `handle_fault()` on the same core at depth 1.
The engine appends a nested-fault TLV into space reserved in the slot for it, sets the `nested`
flag, seals and publishes whatever the primary capture had committed, prints it and calls
`on_crash` with `nested = true`. It never recurses into the primary capture. If the nested
callback resumes, the primary capture continues and its final record keeps the nested TLV.

On Cortex-M a fault inside the HardFault handler is a lockup, not an exception; nesting is only
observable when the first fault was taken by a configurable handler (MemManage/BusFault/
UsageFault) or NMI.

## Text dump

Kept compatible with Elysium (`tools/crash_monitor.py` regex `^\s+(PC|LR)\s*:\s*([0-9A-Fa-f]{8})\s*$`,
verified by a unit test and by running Elysium's own `process_crash_dump()` on a QEMU log, which
resolved PC and LR to `triggers.S:25` and `app.cpp:175` via addr2line). Lines end in `\r\n`.

```
=== CRASH DUMP BEGIN ===
Fault: UsageFault
Record: arch=armv7-m core=0 seq=1 flags=11 (frame_valid,sp_in_bounds)
Thread: main (id=1)
Registers:
  PC  : 00002448
  LR  : 0000026D
  SP  : 20001194
  R0  : 00000001
  ...
  xPSR: 41000200
  R4  : 20001194
  ...
  MSP : 2003FFF8
  PSP : 20001170
  CONTROL: 00000000
Fault Status:
  CFSR : 02000000
  HFSR : 00000000
  MMFAR: 00000000
  BFAR : 00000000
  AFSR : 00000000
  SHCSR: 00070008
Decoded:
  -> DIVBYZERO: Divide by zero
Stack: base=20000000 limit=20040000 sp=20001194
Flight recorder: frozen id=42
Build ID: C110C84500000001
Stack snapshot: start=20001170 bytes=64
  20001170: 00000001 00000000 00000000 40004000
  ...
EXC_RETURN: FFFFFFFD
=== CRASH DUMP END ===
```

Differences from Elysium: SP is the pre-exception SP; R4-R11, MSP, PSP, CONTROL, PRIMASK,
BASEPRI, FAULTMASK are added; "Fault address:" appears only for a hardware-validated address;
"Stack:" shows base/limit/sp instead of base/size; the "Record:" line and snapshot are new. Values
are 16 hex digits on 64-bit architectures. Output is limited by `emergency_output::budget`; the
END marker is always emitted. `write_hex()` emits the raw record (32 bytes per line) between
`=== CRASH RECORD BEGIN ===` / `=== CRASH RECORD END ===`.

## Tests

### Mocked (host, GoogleTest) — no exception entry is involved

`src/crash/tests/`: synthetic exception frames in a mapped 32-bit address space and synthetic
ARMv7-A entry blocks; the capture engine is driven with hand-built `fault_report`s.

- `test_record.cpp` (11): header layout against the spec with an independent bitwise CRC model,
  visitor round trip, all-or-nothing TLVs and the nested reserve, every-prefix truncation, bad
  magic/version/length/CRC, every known TLV with good and bad lengths under a valid CRC, 20000
  seeded random mutations (half re-sealed) and 5000 random buffers.
- `test_store.cpp` (10): formatting garbage, warm-reset retention and sequence continuation,
  interrupted and corrupted slots at boot, layout change, never overwriting unpersisted records,
  oldest-persisted reuse, per-core isolation, a threaded claim race (8 threads, 2 cores x 3 slots,
  300 rounds: every slot claimed exactly once per round), and a claim/persist/clear stress test.
- `test_capture.cpp` (12): full capture, optional sources (clock, context name clamped to 32 bytes,
  build id clamped, flight recorder hook, note), stack-bounds hook and overflow suspicion, snapshot
  only from the allowlist and stopping at region ends, truncation to slot capacity, fallback when no
  slot is free, nested fault sealing a partial record, depth-2 fault without recursion, nested
  before the writer started, callback verdict.
- `test_cortex_m.cpp` (13): PSP/MSP selection, pre-exception SP, xPSR[9] pad, FPU extended frame
  (and frame straddling the region end), ARMv6-M differences, invalid SP never dereferenced,
  invalid EXC_RETURN, MSTKERR/STKERR distrust, MLSPERR, MMFAR/BFAR only with valid bits, ABFSR,
  kind from the active IPSR, CFSR table completeness.
- `test_armv7a.cpp` (4): PC adjustment for each exception in ARM and Thumb state, banked registers,
  DFAR/IFAR validity by status, FSR table.
- `test_output.cpp` (16): port of Elysium `test_crash_dump.cpp` (markers, fault name, register
  lines, hex values 0/FFFFFFFF/DEADBEEF/42, CFSR/HFSR/BFAR lines and decoded bits, EXC_RETURN,
  thread name/id/(none), stack line), the crash_monitor regex, budget, corrupt record, hex round
  trip, ARMv7-A decode section.
- `test_posix.cpp` (5, `clio_crash_posix_tests`): real signals in forked children (SIGSEGV with
  si_addr, SIGABRT, `__builtin_trap`, x86 `idiv` by zero) captured into a shared mapping that the
  parent re-attaches as a rebooted system would; decode without ucontext.
- `fuzz_parse.cpp`: libFuzzer target for `parse()` + `write_text()` (`-DCLIO_ENABLE_LIBFUZZER=ON`,
  Clang), also re-sealing inputs with a valid CRC to reach the TLV walker.

Results (this tree): GCC 13 Debug 66/66 + 5/5; Clang 18 ASan+UBSan 66/66 + 5/5; Clang 18 TSan
66/66 with no reports (concurrency tests repeated 5x); libFuzzer 5.38 M executions in 60 s with no
crash.

### Emulated exception entry (QEMU) — `tests/qemu/crash/`

Minimal bare-metal firmware (own vector table, startup, linker script, polled UART output,
semihosting only for exit) built with `arm-none-eabi-gcc` and run under `qemu-system-arm`. The
fault is taken by the real entry stub, decoded from the real SCB/CP15 registers, stored in a
`.noinit` store and printed over UART. The trigger routines put ground truth in r4 (SP before the
faulting instruction) and r5 (address of the faulting instruction); `check.py` decodes the hex
record independently (Python `zlib.crc32`/`struct`) and requires `SP == r4` and `PC == r5`, plus the
expected arch, kind, flags, status bits and fault address. Scenarios:

- `div0`: Cortex-M `UDIV` with `CCR.DIV_0_TRP`, executed with SP = 4 mod 8 to force the xPSR[9]
  pad; on Cortex-A9 (no divide instruction) a Thumb `UDIV`, i.e. an undefined instruction in Thumb
  state, which exercises the LR - 2 adjustment.
- `mem`: store to 0xCCCCCCCC: precise BusFault with BFAR (M3/M4/M7), HardFault (M0); on A9 a
  section translation fault (the firmware enables an identity MMU map with that section unmapped).
  On Cortex-M the callback then requests `SYSRESETREQ`; the second boot must find the record in
  `.noinit`, byte-identical.
- `undef`: `UDF`; on M4/M7 after touching S0 so the extended FP frame is stacked. The callback
  skips the instruction and returns `true`; execution must continue after the fault.

Machines: `mps2-an385` (Cortex-M3), `mps2-an386` (Cortex-M4F), `mps2-an500` (Cortex-M7, ABFSR
read), `microbit` (nRF51, Cortex-M0, ARMv6-M stub), `vexpress-a9` (Cortex-A9).

```
$ OUT=build/agent-crash/qemu tests/qemu/crash/run.sh
PASS an385-div0   PASS an385-mem   PASS an385-undef
PASS an386-div0   PASS an386-mem   PASS an386-undef
PASS an500-div0   PASS an500-mem   PASS an500-undef
PASS microbit-mem PASS microbit-undef
PASS a9-div0      PASS a9-mem      PASS a9-undef
qemu crash tests: 14 passed, 0 failed
```

(QEMU 8.2.2, arm-none-eabi-gcc 13.2.1, about 19 s.) The checks were shown to bite: forcing the
ARMv7-A undefined adjustment to 4 in Thumb state (Elysium's behaviour) fails `a9-div0` with
`PC 0x600137ec != fault address (r5) 0x600137ee`, and dropping the xPSR[9] pad fails `an385-div0`
with `SP 0x20000990 != pre-fault SP (r4) 0x20000994`.

### QEMU fidelity limits

QEMU is not hardware; none of this is hardware validation.

- Bus faults: QEMU reports a store to an unmapped address as a precise BusFault with BFARVALID.
  On silicon, buffered stores are commonly imprecise (IMPRECISERR, BFAR not valid, PC past the
  store) and may be escalated. Clio only records BFAR when BFARVALID, but this path is exercised
  only by unit tests.
- Lazy FP stacking: the extended frame size is exercised; whether QEMU defers the S0-S15 writes is
  not observed, and MLSPERR/LSPERR cannot be provoked. FP registers are not captured.
- ABFSR on the AN500 model reads as 0; asynchronous AXIM/AHBP errors are not modelled.
- No MPU is configured, so MemManage (DACCVIOL/IACCVIOL, MMARVALID) is covered only by unit tests.
- vexpress-a9 with the MMU off treats unmapped physical addresses as RAZ/WI, hence the translation
  fault. Real external aborts (DFSR 0x08, asynchronous 0x16) are covered only by unit tests.
- Warm reset: QEMU keeps RAM across `SYSRESETREQ`. Real parts may lose or scrub RAM (ECC
  initialisation of Cortex-M7 TCM, boot ROMs, brown-out); retained placement is board specific.
- All emulated runs are single core. The SMP claim is covered by host threads only.
- In handler mode `CONTROL.SPSEL` reads 0 (QEMU and architecture); EXC_RETURN[2] is authoritative.

## Provenance (Elysium -> Clio)

Elysium is read-only reference (`ms-os`); nothing was copied verbatim except register names, the
dump markers and line formats (kept for tool compatibility).

| Elysium | Clio | What changed and why |
|---------|------|----------------------|
| `kernel/inc/kernel/crash_dump.hpp` | `capture.hpp` | `fault_handler_c` -> `handle_fault(fault_report&)`; `fault_handler_is_active()` (volatile bool) -> per-core `capture_active(core)` on an atomic depth counter; `crash_dump_init` -> `cortex_m_enable_fault_handlers`; `trigger_test_fault` moved to test firmware |
| `kernel/inc/kernel/crash_dump_arch.hpp` (`fault_info`) | `capture.hpp` (`fault_report`) | fixed 4-register slots with name strings -> id/value lists per `CRASH_FORMAT.md`, u64 values, flags, valid-only fault addresses, frame pointer for the policy callback |
| `kernel/inc/kernel/crash_dump_board.hpp` | `output.hpp` | `board_fault_put_char/flush` -> injected `emergency_output` with a character budget; `board_ensure_output` is the application's job (inside `put_char`'s context); `board_fault_blink` (policy) -> `on_crash` |
| `kernel/src/core/crash_dump_common.cpp` | `capture.cpp`, `output.cpp` | thread lookup via `g_current_tcb` -> `context_source` + `context_name` hook; recovery (`destroy_thread_from_fault`, scheduler switch) removed -> callback; text generated from the binary record (can be reprinted after reboot); evidence stored before printing |
| `kernel/src/arch/cortex-m{3,4,7}/crash_dump_arch.cpp` | `cortex_m.cpp`, `arch/cortex_m_target.cpp`, `decode.cpp` | three near-identical files -> one decoder parameterised by arch; frame validated against the allowlist; pre-exception SP; kind from active IPSR; R4-R11/MSP/PSP/CONTROL/masks; ABFSR on M7 (CPUID part 0xC27); LSPERR, DEBUGEVT added |
| `kernel/src/arch/cortex-m{3,4,7}/fault_handlers.s` | `arch/armv7m_entry.S`, `arch/armv6m_entry.S` | stub builds a 64-byte register block instead of passing the frame pointer; optional emergency stack; resume path; ARMv6-M variant |
| `kernel/src/arch/cortex-a9/crash_dump_arch.cpp` | `armv7a.cpp`, `arch/armv7a_target.cpp`, `decode.cpp` | PC adjustment in C from SPSR.T; banked SP/LR/SPSR of the interrupted mode; DFAR/IFAR only when defined for the status; WnR decoded; full short-descriptor table; core id from MPIDR |
| `kernel/src/arch/cortex-a9/fault_handlers.s` | `arch/armv7a_entry.S` | runs on the ABT/UND stack instead of `SRSDB` onto the faulting SYS stack; unadjusted LR; reads the interrupted mode's banked registers; scheduler resume stub dropped (policy) |
| `boards/*/crash_dump_board.cpp` | not ported | board code; QEMU test boards live in `tests/qemu/crash/*/board.cpp` |
| `test/kernel/test_crash_dump.cpp` | `tests/test_output.cpp` (`DumpTest`) and the other test files | same assertions on the text, driven through the real decode path instead of mocks of arch functions and `setjmp`/`longjmp` around `board_fault_blink` |
| `docs/design/CrashDump.md` | this file | |
| `tools/crash_monitor.py` | unchanged (Elysium) | compatibility kept and verified |
| `kernel/src/arch/*/arch.cpp` (`clear_recoverable_fault_status`), `docs/design/phase-58-a9-fault-restart.md` | `arch/cortex_m_target.cpp`, `arch/armv7a_target.cpp` | sticky fault-status clearing on resume (`CFSR`/`HFSR`/`ABFSR` on Cortex-M, `DFSR`/`IFSR` on Cortex-A9) ported; task-kill / scheduler-restart policy stays in `on_crash` (`report->frame`) |
| `kernel/src/arch/cortex-m*/mpu.cpp` (`HFNMIENA=0`) | Integration note above | MPU configuration belongs to the OS/application; `HFNMIENA=0` requirement documented |

## Elysium assumptions found wrong or fragile

Compared against the ARMv7-M (DDI 0403E) and ARMv7-A (DDI 0406C) architecture manuals.

1. **SP is the frame address, not the pre-exception SP.** `info.sp = stack_frame` on Cortex-M
   (off by 0x20, 0x24, 0x68 or 0x6C) and on A9 the SYS-stack address after `SRSDB` + `PUSH`
   (off by 32). Clio adds the frame size from EXC_RETURN[4] and the xPSR[9] pad (QEMU-verified).
2. **No frame validation before dereference.** The handler indexes MSP/PSP directly. After a stack
   overflow or a stacking error (MSTKERR/STKERR) the read can fault inside the handler (escalation,
   or lockup from HardFault) and the dump is lost. Clio reads the frame only inside allowlisted
   regions and distrusts it on stacking errors.
3. **MMFAR/BFAR stored regardless of valid bits.** `fault_reg[2..3]` are always recorded under
   their names; on Cortex-M3/M4 MMFAR and BFAR may share one physical register, so a stale or the
   other fault's address appears. Clio records a fault address only with MMARVALID/BFARVALID.
4. **Fault type from the stacked xPSR.** `fault_type_name(info.status_reg)` uses the IPSR field of
   the *stacked* xPSR, i.e. the interrupted context's exception number: 0 for thread mode, so a
   thread fault prints "Unknown"; inside an ISR it names that ISR's vector. The active exception
   (the handler's own IPSR) is the fault kind. Not caught by Elysium's tests because the arch layer
   is mocked.
5. **`volatile bool` reentrancy guard is not SMP-safe** (test-and-set is not atomic; one flag for
   all cores of a dual-core A9 Zynq), and a nested fault blinks immediately with no evidence.
   Clio: per-core atomic depth counter; a nested fault seals a partial record plus a nested TLV.
6. **A9 undefined handler always subtracts 4.** In Thumb state `LR_und` is the instruction + 2,
   so the reported PC is 2 bytes early (the handler comment even says it does not adjust). Clio
   adjusts by 2 or 4 from SPSR.T (QEMU-verified with a Thumb undefined instruction).
7. **R4-R11 not captured**, justified in CrashDump.md as unnecessary; they are often the only copy
   of loop variables and pointers in leaf code. Clio captures them in the stub before any C code.
8. **A9 entry stacks onto the faulting context.** `SRSDB` to the SYS stack faults again when the
   abort was a USR/SYS stack overflow (nested abort, `LR_abt` overwritten). For aborts from IRQ or
   SVC mode the saved LR/SP are SYS/USR's, not the faulting mode's. Clio stays on the ABT/UND
   stack and reads the interrupted mode's banked SP/LR/SPSR.
9. **A9 DFAR/IFAR printed for every status**; they are UNKNOWN for asynchronous aborts and debug
   events. DFSR.WnR was not decoded; status 0x04 (cache maintenance) is DFSR-only.
10. **Thread context dereferenced unchecked** (`g_current_tcb->name`) in fault context; a corrupted
    TCB faults the handler. Clio delegates to an OS hook and bounds the copied name to 32 bytes.
11. **Missing decode bits:** LSPERR (CFSR bit 13, ARMv7E-M with FP), HFSR.DEBUGEVT, and ABFSR on
    Cortex-M7, where most data-side bus errors are asynchronous.
12. **HardFault nesting:** on Cortex-M a fault inside the HardFault handler is a lockup, so the
    guard only matters for configurable handlers; not documented in Elysium.
13. **Doc/code mismatch:** CrashDump.md says `crash_dump_init` enables UNALIGN_TRP; the code
    deliberately leaves it off (packed FAT/IPC layouts).

## Not done / limitations

- No bare-metal AArch64 adapter (format ids are defined; the POSIX adapter writes arch 5 on
  AArch64 Linux, not exercised here).
- No ARMv8-M (SFSR/SFAR, stack limit registers, secure frames). Ids are reserved.
- FP registers (S0-S31, FPSCR) are not captured.
- The ARMv6-M stub has no emergency-stack switch; MSP overflow there ends in lockup.
- Only one nested level is recorded; deeper faults return without output (by design).
- Records racing a concurrent `read()` while a nested fault rewrites a published slot can fail
  CRC; the reader sees `corrupt` and should retry.
- Store layout (slot header) is not versioned beyond magic + capacity; a firmware update that
  changes slot geometry discards retained records (counted as `invalid`).
