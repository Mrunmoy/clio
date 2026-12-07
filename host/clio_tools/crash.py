# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Crash record decoding: Clio binary crash records ("CLCR") and Elysium-style text dumps."""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from . import faults
from .elf import EM_AARCH64, EM_ARM, EM_X86_64, ElfFile
from .wire import crc32

CRASH_MAGIC = b"CLCR"
CRASH_BEGIN = "=== CRASH DUMP BEGIN ==="
CRASH_END = "=== CRASH DUMP END ==="

ARCH_NAMES = {
    1: "armv6-m",
    2: "armv7-m",
    3: "armv7e-m",
    4: "armv7-a",
    5: "aarch64",
    6: "x86_64",
    7: "host-simulation",
}
ARCH_MACHINE = {1: EM_ARM, 2: EM_ARM, 3: EM_ARM, 4: EM_ARM, 5: EM_AARCH64, 6: EM_X86_64}
M_PROFILE = (1, 2, 3)

FAULT_KINDS = {
    0: "unknown",
    1: "hardfault",
    2: "memmanage",
    3: "busfault",
    4: "usagefault",
    5: "data abort",
    6: "prefetch abort",
    7: "undefined instruction",
    8: "nmi",
    9: "posix signal",
    10: "assertion",
    11: "watchdog",
    12: "software request",
    13: "secure fault",
    14: "serror/sync exception",
}

FLAG_NAMES = [
    "frame_valid",
    "fpu_frame",
    "nested",
    "stack_overflow_suspected",
    "sp_in_bounds",
    "timestamp_valid",
    "snapshot_truncated",
    "registers_partial",
]

_ARMV7M_REGS = {i: f"r{i}" for i in range(13)}
_ARMV7M_REGS.update({13: "sp", 14: "lr", 15: "pc", 16: "xpsr", 17: "msp", 18: "psp",
                     19: "exc_return", 20: "control", 21: "primask", 22: "basepri",
                     23: "faultmask"})
_ARMV7A_REGS = {i: f"r{i}" for i in range(13)}
_ARMV7A_REGS.update({13: "sp", 14: "lr", 15: "pc", 16: "cpsr", 17: "spsr"})
_AARCH64_REGS = {i: f"x{i}" for i in range(31)}
_AARCH64_REGS.update({31: "sp", 32: "pc", 33: "pstate", 34: "esr_el1", 35: "far_el1"})

# x86_64: DWARF register numbering for 0..16, rflags = DWARF 49 (src/crash record.hpp).
_X86_64_REGS = dict(enumerate(["rax", "rdx", "rcx", "rbx", "rsi", "rdi", "rbp", "rsp", "r8", "r9",
                               "r10", "r11", "r12", "r13", "r14", "r15", "rip"]))
_X86_64_REGS[49] = "rflags"

REGISTER_NAMES = {1: _ARMV7M_REGS, 2: _ARMV7M_REGS, 3: _ARMV7M_REGS, 4: _ARMV7A_REGS,
                  5: _AARCH64_REGS, 6: _X86_64_REGS}
FAULT_REG_NAMES_M = {1: "cfsr", 2: "hfsr", 3: "mmfar", 4: "bfar", 5: "afsr", 6: "shcsr",
                     7: "abfsr", 8: "sfsr", 9: "sfar"}
FAULT_REG_NAMES_A = {1: "dfsr", 2: "ifsr", 3: "dfar", 4: "ifar"}
FAULT_REG_NAMES_POSIX = {1: "signo", 2: "si_code", 3: "errno", 4: "trapno", 5: "error_code"}
FAULT_ADDR_SOURCES = {1: "MMFAR", 2: "BFAR", 3: "DFAR", 4: "IFAR", 5: "FAR_EL1", 6: "si_addr"}
LINUX_SIGNALS = {4: "SIGILL", 5: "SIGTRAP", 6: "SIGABRT", 7: "SIGBUS", 8: "SIGFPE", 11: "SIGSEGV",
                 31: "SIGSYS"}
CLOCK_NOTE = "ticks of the recorded clock domain; not converted to wall-clock time"


class CrashError(ValueError):
    pass


@dataclass
class CrashRecord:
    source: str  # "binary" or "text"
    arch: Optional[int]
    fault_kind: Optional[int]
    fault_name: str
    flags: int = 0
    core: Optional[int] = None
    sequence: Optional[int] = None
    registers: Dict[str, int] = field(default_factory=dict)
    fault_regs: Dict[str, int] = field(default_factory=dict)
    build_id: Optional[bytes] = None
    time: Optional[dict] = None
    context: Optional[dict] = None
    stack_bounds: Optional[dict] = None
    stack_snapshot: Optional[Tuple[int, bytes]] = None
    fault_address: Optional[Tuple[int, str]] = None
    nested: Optional[dict] = None
    flight_recorder: Optional[int] = None
    notes: List[str] = field(default_factory=list)
    unknown_tlvs: List[int] = field(default_factory=list)
    device_decoded: List[str] = field(default_factory=list)  # text dumps: device's own decode
    raw_lines: List[str] = field(default_factory=list)
    offset: int = 0

    @property
    def arch_name(self) -> str:
        return ARCH_NAMES.get(self.arch, f"arch{self.arch}") if self.arch else "unknown"

    @property
    def flag_names(self) -> List[str]:
        return [n for i, n in enumerate(FLAG_NAMES) if self.flags & (1 << i)]

    @property
    def pc(self) -> Optional[int]:
        return self.registers.get("pc", self.registers.get("rip"))

    @property
    def lr(self) -> Optional[int]:
        return self.registers.get("lr", self.registers.get("x30") if self.arch == 5 else None)


def parse_binary(data: bytes, offset: int = 0) -> Tuple[CrashRecord, int]:
    """Parse one CLCR record at data[offset:]. Returns (record, end offset)."""
    if len(data) - offset < 20:
        raise CrashError(f"crash record at offset {offset}: truncated header")
    if data[offset : offset + 4] != CRASH_MAGIC:
        raise CrashError(f"crash record at offset {offset}: bad magic")
    version, arch, kind, flags, total, core, _res, seq = struct.unpack_from(
        "<BBBBHBBI", data, offset + 4
    )
    if version != 1:
        raise CrashError(f"crash record at offset {offset}: unsupported version {version}")
    if total < 20 or offset + total > len(data):
        raise CrashError(
            f"crash record at offset {offset}: total length {total} exceeds input "
            f"({len(data) - offset} bytes): truncated"
        )
    body = data[offset : offset + total - 4]
    (crc,) = struct.unpack_from("<I", data, offset + total - 4)
    if crc32(body) != crc:
        raise CrashError(f"crash record at offset {offset}: CRC mismatch")
    if arch not in ARCH_NAMES:
        raise CrashError(f"crash record at offset {offset}: unknown architecture {arch}")
    rec = CrashRecord("binary", arch, kind, FAULT_KINDS.get(kind, f"kind{kind}"), flags, core, seq,
                      offset=offset)
    regnames = REGISTER_NAMES.get(arch, {})
    if kind == 9:
        fsnames = FAULT_REG_NAMES_POSIX
    elif arch == 4:
        fsnames = FAULT_REG_NAMES_A
    elif arch in (1, 2, 3):
        fsnames = FAULT_REG_NAMES_M
    else:
        fsnames = {}
    pos = 16
    end = len(body)
    while pos < end:
        if pos + 3 > end:
            raise CrashError(f"crash record at offset {offset}: truncated TLV header at {pos}")
        t, ln = struct.unpack_from("<BH", body, pos)
        pos += 3
        if pos + ln > end:
            raise CrashError(f"crash record at offset {offset}: TLV type {t} length {ln} "
                             "exceeds record")
        v = body[pos : pos + ln]
        pos += ln
        _apply_tlv(rec, t, v, regnames, fsnames, offset)
    return rec, offset + total


def _need(cond: bool, what: str, offset: int) -> None:
    if not cond:
        raise CrashError(f"crash record at offset {offset}: malformed {what} TLV")


def _apply_tlv(rec: CrashRecord, t: int, v: bytes, regnames, fsnames, offset: int) -> None:
    if t == 1:
        _need(len(v) % 9 == 0, "registers", offset)
        for i in range(0, len(v), 9):
            rid, val = struct.unpack_from("<BQ", v, i)
            rec.registers[regnames.get(rid, f"reg{rid}")] = val
    elif t == 2:
        _need(len(v) % 5 == 0, "fault status", offset)
        for i in range(0, len(v), 5):
            rid, val = struct.unpack_from("<BI", v, i)
            rec.fault_regs[fsnames.get(rid, f"fsr{rid}")] = val
    elif t == 3:
        _need(len(v) <= 32, "build id", offset)
        rec.build_id = bytes(v)
    elif t == 4:
        _need(len(v) == 17, "time", offset)
        boot, ticks, dom = struct.unpack("<QQB", v)
        rec.time = {"boot_id": boot, "ticks": ticks, "clock_domain": dom}
    elif t == 5:
        _need(4 <= len(v) <= 36, "context", offset)
        (cid,) = struct.unpack_from("<I", v, 0)
        rec.context = {"id": cid, "name": v[4:].decode("utf-8", errors="replace")}
    elif t == 6:
        _need(len(v) == 24, "stack bounds", offset)
        base, limit, sp = struct.unpack("<QQQ", v)
        rec.stack_bounds = {"base": base, "limit": limit, "sp": sp}
    elif t == 7:
        _need(len(v) >= 8, "stack snapshot", offset)
        (start,) = struct.unpack_from("<Q", v, 0)
        rec.stack_snapshot = (start, bytes(v[8:]))
    elif t == 8:
        _need(len(v) == 9, "fault address", offset)
        addr, src = struct.unpack("<QB", v)
        rec.fault_address = (addr, FAULT_ADDR_SOURCES.get(src, f"source{src}"))
    elif t == 9:
        _need(len(v) == 10, "nested fault", offset)
        depth, kind, pc = struct.unpack("<BBQ", v)
        rec.nested = {"depth": depth, "fault_kind": FAULT_KINDS.get(kind, f"kind{kind}"), "pc": pc}
    elif t == 10:
        _need(len(v) == 4, "flight recorder", offset)
        (rec.flight_recorder,) = struct.unpack("<I", v)
    elif t == 11:
        rec.notes.append(v.decode("utf-8", errors="replace"))
    else:
        rec.unknown_tlvs.append(t)


def scan_binary(data: bytes) -> Tuple[List[CrashRecord], List[str]]:
    """Find all CLCR records in data. Invalid candidates are reported, not fatal."""
    out, errors = [], []
    pos = 0
    while True:
        idx = data.find(CRASH_MAGIC, pos)
        if idx < 0:
            break
        try:
            rec, end = parse_binary(data, idx)
            out.append(rec)
            pos = end
        except CrashError as exc:
            errors.append(str(exc))
            pos = idx + 1
    return out, errors


# --- Elysium text dumps ------------------------------------------------------------------------

RE_REG_LINE = re.compile(r"^\s*([A-Za-z][A-Za-z0-9_]*)\s*:\s*([0-9A-Fa-f]{8})\s*$")
RE_STACK = re.compile(r"Stack:\s*base=([0-9A-Fa-f]{8})\s+size=([0-9A-Fa-f]{8})")
RE_THREAD = re.compile(r"Thread:\s*(.*?)\s*(?:\(id=(\d+)\))?\s*$")

_TEXT_FAULT_KIND = {
    "hardfault": 1, "memmanage": 2, "busfault": 3, "usagefault": 4, "data abort": 5,
    "prefetch abort": 6, "undefined instruction": 7, "undefined": 7, "nmi": 8,
}


def split_text_dumps(text: str) -> List[List[str]]:
    """Return the lines between each BEGIN/END marker pair (markers matched as substrings,
    like Elysium's crash_monitor.py). An unterminated dump at the end is returned too."""
    dumps, current = [], None
    for raw in text.split("\n"):
        line = raw.rstrip("\r")
        if CRASH_BEGIN in line:
            current = []
            continue
        if CRASH_END in line:
            if current is not None:
                dumps.append(current)
            current = None
            continue
        if current is not None:
            current.append(line)
    if current is not None:
        dumps.append(current + ["<unterminated: END marker missing>"])
    return dumps


def parse_text_dump(lines: List[str]) -> CrashRecord:
    rec = CrashRecord("text", None, None, "unknown", raw_lines=list(lines))
    section = None
    for line in lines:
        s = line.strip()
        if s.startswith("Fault:"):
            rec.fault_name = s[len("Fault:"):].strip()
            rec.fault_kind = _TEXT_FAULT_KIND.get(rec.fault_name.lower().replace("_", " "))
            continue
        m = RE_THREAD.match(s)
        if s.startswith("Thread:") and m:
            rec.context = {"id": int(m.group(2)) if m.group(2) else None, "name": m.group(1)}
            continue
        if s in ("Registers:", "Fault Status:", "Decoded:"):
            section = s[:-1]
            continue
        m = RE_STACK.search(s)
        if m:
            base, size = int(m.group(1), 16), int(m.group(2), 16)
            rec.stack_bounds = {"base": base, "limit": base + size, "sp": None}
            section = None
            continue
        if section == "Decoded" and s.startswith("->"):
            rec.device_decoded.append(s[2:].strip())
            continue
        m = RE_REG_LINE.match(line)
        if m:
            name, val = m.group(1).lower(), int(m.group(2), 16)
            if name in ("cfsr", "hfsr", "mmfar", "bfar", "afsr", "dfsr", "ifsr", "dfar", "ifar"):
                rec.fault_regs[name] = val
            elif name == "exc_return":
                rec.registers["exc_return"] = val
            else:
                rec.registers[name] = val
    if "dfsr" in rec.fault_regs or "ifsr" in rec.fault_regs:
        rec.arch = 4
    elif "cfsr" in rec.fault_regs or "hfsr" in rec.fault_regs:
        rec.arch = 2  # ARMv7-M family; exact profile variant is not in the text dump
    return rec


# --- report ------------------------------------------------------------------------------------


def check_elf(rec: CrashRecord, elf: ElfFile, allow_mismatch: bool) -> List[str]:
    warnings = []
    if rec.arch in ARCH_MACHINE and elf.e_machine != ARCH_MACHINE[rec.arch]:
        raise CrashError(
            f"ELF {elf.path} is {elf.machine_name}, but the crash record is {rec.arch_name}"
        )
    if rec.arch == 7:
        warnings.append("host-simulation crash record: ELF architecture not checked")
    if rec.build_id is not None:
        bid = elf.build_id()
        if bid is None:
            warnings.append("ELF has no GNU build-id note: build not verified")
        elif bid != rec.build_id:
            msg = (f"build id mismatch: crash record {rec.build_id.hex()}, ELF {bid.hex()}")
            if not allow_mismatch:
                raise CrashError(msg + " (use --allow-mismatch to symbolicate anyway)")
            warnings.append(msg + " (--allow-mismatch: symbols may be wrong)")
    elif rec.source == "binary":
        warnings.append("crash record carries no build id: build not verified")
    return warnings


def code_address(rec: CrashRecord, value: int) -> int:
    """Clear the Thumb bit for ARM targets (M-profile is always Thumb; A-profile Thumb
    addresses carry bit 0 in LR)."""
    if rec.arch in (1, 2, 3, 4) or rec.arch is None:
        return value & ~1
    return value


def is_exc_return(rec: CrashRecord, value: int) -> bool:
    return rec.arch in (None, 1, 2, 3) and value & 0xFFFFFF00 == 0xFFFFFF00


@dataclass
class Lookup:
    label: str
    value: int
    lookup: int
    note: str


def plan_lookups(rec: CrashRecord) -> List[Lookup]:
    out = []
    imprecise = bool(rec.fault_regs.get("cfsr", 0) & faults.IMPRECISERR)
    pc = rec.pc
    if pc is not None:
        note = "faulting instruction as recorded by the device"
        if imprecise:
            note = ("imprecise bus fault: PC is where the core was when the error was signalled, "
                    "NOT the faulting instruction")
        if rec.arch == 4 and rec.fault_kind in (5, 6):
            note = "PC as recorded by the device's abort handler (verify its return-address adjustment)"
        out.append(Lookup("PC", pc, code_address(rec, pc), note))
    lr = rec.lr
    if lr is not None:
        if is_exc_return(rec, lr):
            out.append(Lookup("LR", lr, -1, "LR holds an EXC_RETURN value, not a code address"))
        else:
            ret = code_address(rec, lr)
            out.append(Lookup("LR", lr, ret, "return address (the instruction after the call)"))
            if ret > 0:
                out.append(Lookup("LR-1", lr, ret - 1,
                                  "call site, HEURISTIC: LR-1 assumes LR was set by a call "
                                  "and not overwritten"))
    if rec.nested and rec.nested.get("pc"):
        p = rec.nested["pc"]
        out.append(Lookup("nested PC", p, code_address(rec, p), "PC of the nested fault"))
    return out


def stack_candidates(rec: CrashRecord, elf: Optional[ElfFile]) -> List[Tuple[int, int]]:
    """Words in the stack snapshot that fall in executable ELF segments.

    Returns (stack address, value). These are candidates only: a stale return address, a
    function pointer or data that happens to look like code are indistinguishable here.
    """
    if rec.stack_snapshot is None or elf is None:
        return []
    start, data = rec.stack_snapshot
    width = 8 if rec.arch in (5, 6) or (rec.arch == 7 and elf.is64) else 4
    fmt = "<Q" if width == 8 else "<I"
    out = []
    for i in range(0, len(data) - width + 1, width):
        (v,) = struct.unpack_from(fmt, data, i)
        if rec.arch in (1, 2, 3) and not v & 1:
            continue  # return addresses on M-profile always carry the Thumb bit
        if elf.is_executable_address(code_address(rec, v)):
            out.append((start + i, v))
    return out


def fault_status_lines(rec: CrashRecord) -> List[str]:
    out = []
    fr = rec.fault_regs
    if rec.arch in (None, 1, 2, 3) and ("cfsr" in fr or "hfsr" in fr):
        if "cfsr" in fr:
            out.append(f"CFSR  = 0x{fr['cfsr']:08x}")
            out += [f"  {n}: {d}" for n, d in faults.decode_cfsr(fr["cfsr"])]
        if "hfsr" in fr:
            out.append(f"HFSR  = 0x{fr['hfsr']:08x}")
            out += [f"  {n}: {d}" for n, d in faults.decode_hfsr(fr["hfsr"])]
        out += [s for s in faults.armv7m_fault_addresses(fr.get("cfsr", 0), fr.get("mmfar"),
                                                                 fr.get("bfar"))]
        if rec.arch == 1:
            out.append("  note: ARMv6-M has no CFSR/HFSR; values above came from the record")
    elif rec.arch == 4:
        if "dfsr" in fr:
            out.append(f"DFSR  = 0x{fr['dfsr']:08x}")
            out += [f"  {n}: {d}" for n, d in faults.decode_fsr(fr["dfsr"], False)]
            if "dfar" in fr:
                valid = faults.fault_address_valid_armv7a(fr["dfsr"])
                out.append(f"  DFAR = 0x{fr['dfar']:08x}" +
                           ("" if valid else " (UNKNOWN for this fault type; ignore)"))
        if "ifsr" in fr:
            out.append(f"IFSR  = 0x{fr['ifsr']:08x}")
            out += [f"  {n}: {d}" for n, d in faults.decode_fsr(fr["ifsr"], True)]
            if "ifar" in fr:
                out.append(f"  IFAR = 0x{fr['ifar']:08x}")
    else:
        for k, v in fr.items():
            if k == "signo":
                name = LINUX_SIGNALS.get(v, "unknown")
                out.append(f"signal {v} ({name}, Linux numbering)")
            elif k in ("si_code", "errno", "trapno"):
                out.append(f"{k} = {v}")
            else:
                out.append(f"{k.upper():5} = 0x{v:08x}")
    exc = rec.registers.get("exc_return")
    if exc is not None and rec.arch in (None, 1, 2, 3):
        d = faults.decode_exc_return(exc)
        if d:
            out.append(d)
    return out


def format_report(rec: CrashRecord, symbols: Optional[Dict[int, list]], elf: Optional[ElfFile],
                  warnings: List[str]) -> str:
    L = []
    title = f"Crash ({rec.source}): {rec.fault_name}"
    L.append(title)
    L.append("=" * len(title))
    L.append(f"architecture: {rec.arch_name}" + ("" if rec.source == "binary"
                                                   else " (inferred from register names)"))
    if rec.core is not None:
        L.append(f"core: {rec.core}")
    if rec.sequence is not None:
        L.append(f"crash sequence: {rec.sequence}")
    if rec.source == "binary":
        L.append("flags: " + (", ".join(rec.flag_names) or "none"))
        if not rec.flags & 1:
            L.append("  WARNING: frame_valid clear: register values may not be trustworthy")
        if rec.flags & 0x80:
            L.append("  WARNING: registers_partial: not all registers were captured")
    if rec.context:
        cid = rec.context.get("id")
        L.append(f"context: {rec.context.get('name') or '-'}" + (f" (id={cid})" if cid is not None else ""))
    if rec.time:
        L.append(f"time: boot {rec.time['boot_id']}, {rec.time['ticks']} ticks in domain "
                 f"{rec.time['clock_domain']} ({CLOCK_NOTE})")
    if rec.build_id is not None:
        L.append(f"build id: {rec.build_id.hex()}")
    for w in warnings:
        L.append(f"warning: {w}")
    L.append("")
    L.append("Registers:")
    for k, v in rec.registers.items():
        L.append(f"  {k:<10} 0x{v:08x}" if v <= 0xFFFFFFFF else f"  {k:<10} 0x{v:016x}")
    fs = fault_status_lines(rec)
    if fs:
        L.append("")
        L.append("Fault status (decoded by clio):")
        L += ["  " + s for s in fs]
    if rec.device_decoded:
        L.append("Device-reported decode:")
        L += ["  -> " + s for s in rec.device_decoded]
    if rec.fault_address:
        L.append(f"fault address: 0x{rec.fault_address[0]:x} (from {rec.fault_address[1]}, "
                 "hardware marked valid)")
    if rec.stack_bounds:
        b = rec.stack_bounds
        line = f"stack: base=0x{b['base']:x} limit=0x{b['limit']:x}"
        if b.get("sp") is not None:
            lo, hi = min(b["base"], b["limit"]), max(b["base"], b["limit"])
            inb = lo <= b["sp"] <= hi
            line += f" sp=0x{b['sp']:x} ({'within' if inb else 'OUTSIDE'} bounds)"
        L.append(line)
    if rec.flags & 0x08:
        L.append("stack overflow suspected (device flag)")
    if rec.nested:
        n = rec.nested
        L.append(f"nested fault: depth {n['depth']}, {n['fault_kind']}, pc=0x{n['pc']:x}")
    if rec.flight_recorder is not None:
        L.append(f"flight recorder snapshot: {rec.flight_recorder}")
    for note in rec.notes:
        L.append(f"note: {note}")
    if rec.unknown_tlvs:
        L.append(f"skipped unknown TLV types: {rec.unknown_tlvs}")

    L.append("")
    L.append("Symbolicated (verified registers):")
    for lk in plan_lookups(rec):
        if lk.lookup < 0 or symbols is None:
            sym = "" if lk.lookup < 0 else " -> <not symbolicated>"
            L.append(f"  {lk.label:<9} 0x{lk.value:08x}{sym}  [{lk.note}]")
            continue
        frames = symbols.get(lk.lookup) or []
        shown = f"0x{lk.value:08x}" + (f" (lookup 0x{lk.lookup:08x})" if lk.lookup != lk.value else "")
        L.append(f"  {lk.label:<9} {shown}  [{lk.note}]")
        if not frames:
            L.append("      <no symbol>")
        for f in frames:
            L.append(f"      {f}")
    cands = stack_candidates(rec, elf)
    if rec.stack_snapshot is not None:
        L.append("")
        L.append("Candidate return addresses from stack snapshot (unverified):")
        L.append("  (words that point into executable code; NOT a verified call stack - they may be "
                 "stale frames, function pointers or data)")
        if rec.flags & 0x40:
            L.append("  snapshot truncated by the device")
        if elf is None:
            L.append("  <no ELF given: cannot classify words>")
        elif not cands:
            L.append("  <none found>")
        for addr, v in cands:
            frames = (symbols or {}).get(_candidate_lookup_addr(rec, v))
            sym = frames[-1].__str__() if frames else "<not symbolicated>"
            L.append(f"  [sp 0x{addr:x}] 0x{v:08x} -> call site? {sym}")
    return "\n".join(L)


def _candidate_lookup_addr(rec: CrashRecord, value: int) -> int:
    addr = code_address(rec, value)
    if rec.arch in (1, 2, 3, 4) and addr > 0:
        return addr - 1
    return addr


def format_json(rec: CrashRecord, symbols: Optional[Dict[int, list]], elf: Optional[ElfFile],
                warnings: List[str]) -> dict:
    """Machine-readable JSON representation of a decoded crash record."""
    def _frames(addr: int):
        if symbols is None:
            return None
        return [
            {"function": f.function, "location": f.location, "inlined": f.inlined}
            for f in (symbols.get(addr) or [])
        ]

    lookups = []
    for lk in plan_lookups(rec):
        lookups.append({
            "label": lk.label,
            "value": lk.value,
            "lookup": lk.lookup if lk.lookup >= 0 else None,
            "note": lk.note,
            "frames": _frames(lk.lookup) if lk.lookup >= 0 else None,
        })

    cands = []
    for addr, v in stack_candidates(rec, elf):
        lk_addr = _candidate_lookup_addr(rec, v)
        cands.append({
            "stack_address": addr,
            "value": v,
            "lookup": lk_addr,
            "frames": _frames(lk_addr),
        })

    return {
        "source": rec.source,
        "arch": rec.arch,
        "arch_name": rec.arch_name,
        "fault_kind": rec.fault_kind,
        "fault_name": rec.fault_name,
        "core": rec.core,
        "sequence": rec.sequence,
        "flags": rec.flags,
        "flag_names": rec.flag_names,
        "offset": rec.offset,
        "context": rec.context,
        "time": rec.time,
        "build_id": rec.build_id.hex() if rec.build_id is not None else None,
        "warnings": list(warnings),
        "registers": dict(rec.registers),
        "fault_regs": dict(rec.fault_regs),
        "fault_status": fault_status_lines(rec),
        "device_decoded": list(rec.device_decoded),
        "fault_address": (
            {"address": rec.fault_address[0], "source": rec.fault_address[1]}
            if rec.fault_address is not None else None
        ),
        "stack_bounds": rec.stack_bounds,
        "stack_snapshot": (
            {"start": rec.stack_snapshot[0], "length": len(rec.stack_snapshot[1])}
            if rec.stack_snapshot is not None else None
        ),
        "nested": rec.nested,
        "flight_recorder": rec.flight_recorder,
        "notes": list(rec.notes),
        "unknown_tlvs": list(rec.unknown_tlvs),
        "lookups": lookups,
        "stack_candidates": cands,
    }


def all_lookup_addresses(rec: CrashRecord, elf: Optional[ElfFile]) -> List[int]:
    addrs = [lk.lookup for lk in plan_lookups(rec) if lk.lookup >= 0]
    for _, v in stack_candidates(rec, elf):
        addrs.append(_candidate_lookup_addr(rec, v))
    return addrs


def load_crashes(data: bytes) -> Tuple[List[CrashRecord], List[str]]:
    """Detect input type: text dumps, binary records, or a Clio capture carrying crash records."""
    errors: List[str] = []
    text = data.decode("utf-8", errors="replace")
    records: List[CrashRecord] = []
    if CRASH_BEGIN in text:
        for lines in split_text_dumps(text):
            records.append(parse_text_dump(lines))
        return records, errors
    found, errs = scan_binary(data)
    records += found
    errors += errs
    if not found:
        # crash records embedded in framed Clio records are COBS-encoded: decode the stream
        from .wire import KIND_CRASH, TAG_BYTES, iter_stream

        items, _stats, _cap = iter_stream(data)
        for item in items:
            r = item.record
            if r is None or r.kind != KIND_CRASH:
                continue
            for a in r.args:
                if a.tag == TAG_BYTES and a.value[:4] == CRASH_MAGIC:
                    f2, e2 = scan_binary(a.value)
                    records += f2
                    errors += e2
    return records, errors
