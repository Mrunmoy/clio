# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Fault status register decoders.

ARMv7-M: CFSR (MMFSR/BFSR/UFSR), HFSR, MMFAR, BFAR per the ARMv7-M Architecture Reference
Manual (DDI 0403E) B3.2.15-B3.2.18. ARMv7-A: DFSR/IFSR short-descriptor fault status encodings
per the ARMv7-A/R Architecture Reference Manual (DDI 0406C) B3.13.3, tables B3-23/B3-24.
"""

from __future__ import annotations

from typing import List, Optional, Tuple

# (bit, name, description)
CFSR_BITS = [
    (0, "IACCVIOL", "MemManage: instruction access violation (MPU or XN region)"),
    (1, "DACCVIOL", "MemManage: data access violation"),
    (3, "MUNSTKERR", "MemManage: fault on unstacking for exception return"),
    (4, "MSTKERR", "MemManage: fault on stacking for exception entry"),
    (5, "MLSPERR", "MemManage: fault during lazy floating-point state preservation"),
    (7, "MMARVALID", "MMFAR holds a valid fault address"),
    (8, "IBUSERR", "BusFault: instruction bus error (on prefetch of an executed instruction)"),
    (9, "PRECISERR", "BusFault: precise data bus error (stacked PC is the faulting instruction)"),
    (10, "IMPRECISERR", "BusFault: imprecise data bus error (stacked PC is NOT the faulting "
                        "instruction)"),
    (11, "UNSTKERR", "BusFault: fault on unstacking for exception return"),
    (12, "STKERR", "BusFault: fault on stacking for exception entry"),
    (13, "LSPERR", "BusFault: fault during lazy floating-point state preservation"),
    (15, "BFARVALID", "BFAR holds a valid fault address"),
    (16, "UNDEFINSTR", "UsageFault: undefined instruction"),
    (17, "INVSTATE", "UsageFault: invalid state (EPSR.T or IT bits; e.g. branch to ARM-state "
                     "address)"),
    (18, "INVPC", "UsageFault: invalid PC load on exception return (bad EXC_RETURN)"),
    (19, "NOCP", "UsageFault: coprocessor access while disabled or absent"),
    (20, "STKOF", "UsageFault: stack overflow (ARMv8-M stack limit check; reserved in ARMv7-M)"),
    (24, "UNALIGNED", "UsageFault: unaligned access with CCR.UNALIGN_TRP set or unsupported "
                      "unaligned access"),
    (25, "DIVBYZERO", "UsageFault: divide by zero with CCR.DIV_0_TRP set"),
]
CFSR_RESERVED_MASK = 0xFCE04044  # bits 2, 6, 14, 21-23, 26-31 (bit 20 is STKOF on v8-M)

HFSR_BITS = [
    (1, "VECTTBL", "BusFault on vector table read during exception processing"),
    (30, "FORCED", "configurable fault escalated to HardFault (see CFSR)"),
    (31, "DEBUGEVT", "debug event while halting debug disabled"),
]
HFSR_RESERVED_MASK = 0x3FFFFFFD

MMARVALID = 1 << 7
BFARVALID = 1 << 15
IMPRECISERR = 1 << 10


def decode_bits(value: int, table) -> List[Tuple[str, str]]:
    return [(name, desc) for bit, name, desc in table if value & (1 << bit)]


def decode_cfsr(cfsr: int) -> List[Tuple[str, str]]:
    out = decode_bits(cfsr, CFSR_BITS)
    if cfsr & CFSR_RESERVED_MASK:
        out.append(("RESERVED", f"reserved bits set: 0x{cfsr & CFSR_RESERVED_MASK:08x}"))
    return out


def decode_hfsr(hfsr: int) -> List[Tuple[str, str]]:
    out = decode_bits(hfsr, HFSR_BITS)
    if hfsr & HFSR_RESERVED_MASK:
        out.append(("RESERVED", f"reserved bits set: 0x{hfsr & HFSR_RESERVED_MASK:08x}"))
    return out


def armv7m_fault_addresses(cfsr: int, mmfar: Optional[int], bfar: Optional[int]) -> List[str]:
    """MMFAR/BFAR are meaningful only when CFSR marks them valid (B3.2.17, B3.2.18)."""
    out = []
    if mmfar is not None:
        if cfsr & MMARVALID:
            out.append(f"MMFAR = 0x{mmfar:08x} (valid: MMARVALID set)")
        else:
            out.append(f"MMFAR = 0x{mmfar:08x} (NOT valid: MMARVALID clear; ignore)")
    if bfar is not None:
        if cfsr & BFARVALID:
            out.append(f"BFAR = 0x{bfar:08x} (valid: BFARVALID set)")
        else:
            out.append(f"BFAR = 0x{bfar:08x} (NOT valid: BFARVALID clear; ignore)")
    return out


def decode_exc_return(value: int) -> Optional[str]:
    if value & 0xFFFFFF00 != 0xFFFFFF00:
        return None
    mode = "thread mode" if value & 0x8 else "handler mode"
    stack = "PSP" if value & 0x4 else "MSP"
    fp = "basic frame" if value & 0x10 else "extended (FP) frame"
    return f"EXC_RETURN 0x{value:08x}: return to {mode} using {stack}, {fp}"


# ARMv7-A short-descriptor FS[4:0] = {FSR[10], FSR[3:0]}. (code, description, data, instr)
SHORT_FS = {
    0b00001: ("Alignment fault", True, False),
    0b00100: ("Fault on instruction cache maintenance", True, False),
    0b01100: ("Synchronous external abort on translation table walk, first level", True, True),
    0b01110: ("Synchronous external abort on translation table walk, second level", True, True),
    0b11100: ("Synchronous parity error on translation table walk, first level", True, True),
    0b11110: ("Synchronous parity error on translation table walk, second level", True, True),
    0b00101: ("Translation fault, first level (section)", True, True),
    0b00111: ("Translation fault, second level (page)", True, True),
    0b00011: ("Access flag fault, first level (section)", True, True),
    0b00110: ("Access flag fault, second level (page)", True, True),
    0b01001: ("Domain fault, first level (section)", True, True),
    0b01011: ("Domain fault, second level (page)", True, True),
    0b01101: ("Permission fault, first level (section)", True, True),
    0b01111: ("Permission fault, second level (page)", True, True),
    0b00010: ("Debug event", True, True),
    0b01000: ("Synchronous external abort", True, True),
    0b10000: ("TLB conflict abort", True, True),
    0b10100: ("IMPLEMENTATION DEFINED (lockdown)", True, False),
    0b11010: ("IMPLEMENTATION DEFINED (coprocessor abort)", True, False),
    0b11001: ("Synchronous parity error on memory access", True, True),
    0b10110: ("Asynchronous external abort", True, False),
    0b11000: ("Asynchronous parity error on memory access", True, False),
}


def short_fs(value: int) -> int:
    return ((value >> 6) & 0x10) | (value & 0xF)


def decode_fsr(value: int, instruction: bool) -> List[Tuple[str, str]]:
    """Decode DFSR (instruction=False) or IFSR (instruction=True)."""
    name = "IFSR" if instruction else "DFSR"
    out = []
    if value & (1 << 9):
        out.append(("LPAE", f"{name}.LPAE=1: long-descriptor format; short-descriptor decode "
                            "does not apply"))
        return out
    fs = short_fs(value)
    entry = SHORT_FS.get(fs)
    if entry is None or (instruction and not entry[2]) or (not instruction and not entry[1]):
        out.append(("FS", f"FS=0b{fs:05b}: reserved/unknown encoding for {name}"))
    else:
        out.append(("FS", f"FS=0b{fs:05b}: {entry[0]}"))
    if not instruction:
        domain = (value >> 4) & 0xF
        if entry is not None and fs in (0b01001, 0b01011, 0b01101, 0b01111, 0b00101, 0b00111,
                                        0b00011, 0b00110):
            out.append(("Domain", f"domain {domain}"))
        out.append(("WnR", "write access" if value & (1 << 11) else "read access"))
        if value & (1 << 13):
            out.append(("CM", "fault on cache maintenance operation"))
    if value & (1 << 12):
        out.append(("ExT", "external abort type: implementation-defined classification set"))
    return out


def fault_address_valid_armv7a(dfsr: int) -> bool:
    """DFAR is UNKNOWN for asynchronous aborts and debug events (B3.13.3)."""
    fs = short_fs(dfsr)
    return fs not in (0b10110, 0b11000, 0b00010)
