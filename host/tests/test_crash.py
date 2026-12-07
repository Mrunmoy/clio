# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Crash records, Elysium text dumps, fault decoders and symbolication."""

import struct
import subprocess
import types

import pytest

from conftest import compile_c, have
from clio_tools import crash, faults
from clio_tools.crash import CrashError, parse_binary, parse_text_dump, split_text_dumps
from clio_tools.elf import ElfFile
from clio_tools.encoder import (
    CaptureWriter,
    build_elf,
    crash_record,
    tlv_fault_status,
    tlv_registers,
    tlv_stack,
)
from clio_tools.symbolize import Symbolizer, SymbolizerError, parse_addr2line

# Elysium ms-os test/tools/test_crash_monitor.py sample, verbatim.
ELYSIUM_SAMPLE = """\
=== CRASH DUMP BEGIN ===
Fault: HardFault
Thread: led (id=1)
Registers:
  PC  : 08000ABC
  LR  : 08000A34
  SP  : 200007B8
  R0  : 00000000
  R1  : 00000001
  R2  : 20000400
  R3  : 00000000
  R12 : 00000000
  xPSR: 61000000
Fault Status:
  CFSR : 00008200
  HFSR : 40000000
  MMFAR: 00000000
  BFAR : CCCCCCCC
Decoded:
  -> FORCED: Escalated to HardFault
  -> PRECISERR: Precise data bus error
  -> BFARVALID: BFAR = CCCCCCCC
Stack: base=20000400 size=00000400
EXC_RETURN: FFFFFFFD
=== CRASH DUMP END ===
"""

BUILD = bytes(range(20))


# --- Elysium behaviour preserved ---------------------------------------------------------------


def test_elysium_register_extraction():
    rec = parse_text_dump(split_text_dumps(ELYSIUM_SAMPLE)[0])
    assert rec.pc == 0x08000ABC and rec.lr == 0x08000A34
    assert rec.registers["sp"] == 0x200007B8 and rec.registers["xpsr"] == 0x61000000
    assert rec.fault_regs == {"cfsr": 0x8200, "hfsr": 0x40000000, "mmfar": 0, "bfar": 0xCCCCCCCC}
    assert rec.registers["exc_return"] == 0xFFFFFFFD
    assert rec.context == {"id": 1, "name": "led"}
    assert rec.stack_bounds == {"base": 0x20000400, "limit": 0x20000800, "sp": None}
    assert rec.fault_name == "HardFault" and rec.arch == 2
    assert rec.device_decoded[0] == "FORCED: Escalated to HardFault"


def test_elysium_markers_matched_as_substrings():
    text = "boot\r\n[00:01] === CRASH DUMP BEGIN ===\r\n  PC  : 08000ABC\r\nxx === CRASH DUMP END ===\r\n"
    (dump,) = split_text_dumps(text)
    assert dump == ["  PC  : 08000ABC"]


def test_unterminated_dump_is_kept_and_flagged():
    (dump,) = split_text_dumps("=== CRASH DUMP BEGIN ===\n  PC  : 08000ABC\n")
    assert dump[-1].startswith("<unterminated")


def test_independent_decode_agrees_with_device_decode():
    names = [n for n, _ in faults.decode_cfsr(0x8200)] + [n for n, _ in faults.decode_hfsr(0x40000000)]
    assert names == ["PRECISERR", "BFARVALID", "FORCED"]
    assert faults.armv7m_fault_addresses(0x8200, 0, 0xCCCCCCCC) == [
        "MMFAR = 0x00000000 (NOT valid: MMARVALID clear; ignore)",
        "BFAR = 0xcccccccc (valid: BFARVALID set)",
    ]


def fake_run(stdout, rc=0):
    calls = []

    def run(cmd, **kw):
        calls.append(cmd)
        return types.SimpleNamespace(returncode=rc, stdout=stdout, stderr="boom")

    return run, calls


def test_addr2line_invocation_like_elysium(monkeypatch):
    monkeypatch.setattr(crash, "ARCH_MACHINE", crash.ARCH_MACHINE)
    run, calls = fake_run("0x08000abc\nledThread(void*)\n/home/user/app/threads/main.cpp:42\n")
    monkeypatch.setattr("shutil.which", lambda exe: "/usr/bin/" + exe)
    sym = Symbolizer("build/app/threads/threads", "arm-none-eabi-", "addr2line", runner=run)
    res = sym.lookup([0x08000ABC])
    (cmd,) = calls
    assert cmd[0].endswith("arm-none-eabi-addr2line")
    assert "-fiaC" in cmd and "-e" in cmd and "build/app/threads/threads" in cmd
    assert "0x8000abc" in cmd
    assert str(res[0x08000ABC][0]) == "ledThread(void*) at /home/user/app/threads/main.cpp:42"


def test_addr2line_multiple_and_inline_frames():
    out = ("0x08000abc\ninlined_helper\n/src/h.hpp:7\nledThread(void*)\n/src/main.cpp:42\n"
           "0x08000a34\nkernel::yield()\n/src/kernel.cpp:102\n"
           "0x08000000\n??\n??:0\n")
    res = parse_addr2line(out, [0x08000ABC, 0x08000A34, 0x08000000])
    assert [str(f) for f in res[0x08000ABC]] == [
        "inlined_helper at /src/h.hpp:7 (inlined)", "ledThread(void*) at /src/main.cpp:42"]
    assert str(res[0x08000A34][0]) == "kernel::yield() at /src/kernel.cpp:102"
    assert str(res[0x08000000][0]) == "?? at <unknown>"


def test_addr2line_failure_and_missing_tool(monkeypatch):
    run, _ = fake_run("", rc=1)
    monkeypatch.setattr("shutil.which", lambda exe: "/usr/bin/" + exe)
    with pytest.raises(SymbolizerError, match="failed: boom"):
        Symbolizer("x.elf", "arm-none-eabi-", "addr2line", runner=run).lookup([1])
    monkeypatch.setattr("shutil.which", lambda exe: None)
    with pytest.raises(SymbolizerError, match="no symbolizer found"):
        Symbolizer("x.elf", "nonexistent-", "auto")


def test_empty_lookup_runs_nothing(monkeypatch):
    run, calls = fake_run("")
    monkeypatch.setattr("shutil.which", lambda exe: "/usr/bin/" + exe)
    assert Symbolizer("x.elf", "", "addr2line", runner=run).lookup([]) == {}
    assert calls == []


# --- fault status decoders --------------------------------------------------------------------


@pytest.mark.parametrize("cfsr,names", [
    (0x00000001, ["IACCVIOL"]),
    (0x00000082, ["DACCVIOL", "MMARVALID"]),
    (0x00000400, ["IMPRECISERR"]),
    (0x00010000, ["UNDEFINSTR"]),
    (0x00020000, ["INVSTATE"]),
    (0x02000000, ["DIVBYZERO"]),
    (0x01000000, ["UNALIGNED"]),
    (0x00001000, ["STKERR"]),
    (0x00000010, ["MSTKERR"]),
    (0x00080000, ["NOCP"]),
    (0x00040000, ["INVPC"]),
    (0x00000004, ["RESERVED"]),
])
def test_cfsr_bits(cfsr, names):
    assert [n for n, _ in faults.decode_cfsr(cfsr)] == names


def test_hfsr_bits():
    assert [n for n, _ in faults.decode_hfsr(0x80000002)] == ["VECTTBL", "DEBUGEVT"]


@pytest.mark.parametrize("fsr,instr,text", [
    (0x00000001, False, "Alignment fault"),
    (0x00000005, False, "Translation fault, first level"),
    (0x00000007, True, "Translation fault, second level"),
    (0x0000080D, False, "Permission fault, first level"),
    (0x00000008, False, "Synchronous external abort"),
    (0x00000406, False, "Asynchronous external abort"),  # FS = 1_0110
    (0x00000408, False, "Asynchronous parity error"),
    (0x00000001, True, "reserved/unknown encoding for IFSR"),  # alignment not valid in IFSR
    (0x00000200, False, "long-descriptor format"),
])
def test_short_descriptor_fsr(fsr, instr, text):
    decoded = faults.decode_fsr(fsr, instr)
    assert text in decoded[0][1]


def test_dfsr_wnr_and_domain():
    d = dict(faults.decode_fsr(0x0000083D, False))  # domain 3, permission fault, write
    assert d["WnR"] == "write access" and d["Domain"] == "domain 3"
    assert not faults.fault_address_valid_armv7a(0x406)
    assert faults.fault_address_valid_armv7a(0x805)


def test_exc_return_decode():
    assert "thread mode using PSP, basic frame" in faults.decode_exc_return(0xFFFFFFFD)
    assert "handler mode using MSP, extended (FP) frame" in faults.decode_exc_return(0xFFFFFFE1)
    assert faults.decode_exc_return(0x08000001) is None


# --- binary crash records ---------------------------------------------------------------------


def m4_record(pc=0x08000100, lr=0x08000201, extra=(), flags=0x31, build_id=BUILD):
    tlvs = [tlv_registers([(15, pc), (14, lr), (13, 0x20000F00), (16, 0x61000000)]),
            tlv_fault_status([(1, 0x8200), (2, 0x40000000), (4, 0x40001000)])]
    if build_id is not None:
        tlvs.append((3, build_id))
    tlvs += list(extra)
    return crash_record(3, 1, flags, core=0, sequence=7, tlvs=tlvs)


def test_parse_binary_record_fields():
    extra = [(4, struct.pack("<QQB", 9, 123456, 0)), (5, struct.pack("<I", 4) + b"worker"),
             (6, struct.pack("<QQQ", 0x20001000, 0x20000000, 0x20000F00)),
             (8, struct.pack("<QB", 0x40001000, 2)), (9, struct.pack("<BBQ", 1, 3, 0x08000300)),
             (10, struct.pack("<I", 55)), (11, b"assert x > 0"), (200, b"future")]
    rec, end = parse_binary(m4_record(extra=extra))
    assert rec.arch_name == "armv7e-m" and rec.fault_name == "hardfault" and rec.sequence == 7
    assert rec.pc == 0x08000100 and rec.registers["xpsr"] == 0x61000000
    assert rec.fault_regs == {"cfsr": 0x8200, "hfsr": 0x40000000, "bfar": 0x40001000}
    assert rec.build_id == BUILD and rec.time["ticks"] == 123456
    assert rec.context == {"id": 4, "name": "worker"}
    assert rec.fault_address == (0x40001000, "BFAR")
    assert rec.nested["fault_kind"] == "busfault" and rec.flight_recorder == 55
    assert rec.notes == ["assert x > 0"] and rec.unknown_tlvs == [200]
    assert rec.flag_names == ["frame_valid", "sp_in_bounds", "timestamp_valid"]


@pytest.mark.parametrize("mutate,msg", [
    (lambda r: r[:10], "truncated header"),
    (lambda r: r[:-1], "truncated"),
    (lambda r: r[:-1] + bytes([r[-1] ^ 1]), "CRC mismatch"),
    (lambda r: r[:4] + b"\x02" + r[5:], "unsupported version"),
])
def test_binary_record_rejections(mutate, msg):
    with pytest.raises(CrashError, match=msg):
        parse_binary(mutate(m4_record()))


def test_tlv_overrun_and_bad_lengths():
    rec = crash_record(3, 1, tlvs=[(1, b"\x00" * 8)])
    with pytest.raises(CrashError, match="malformed registers"):
        parse_binary(rec)
    rec = crash_record(3, 1, tlvs=[(4, b"\x00" * 3)])
    with pytest.raises(CrashError, match="malformed time"):
        parse_binary(rec)
    good = bytearray(crash_record(3, 1, tlvs=[(11, b"abc")]))
    struct.pack_into("<H", good, 17, 100)  # TLV length beyond the record
    body = bytes(good[:-4])
    import zlib
    bad = body + struct.pack("<I", zlib.crc32(body))
    with pytest.raises(CrashError, match="exceeds record"):
        parse_binary(bad)


def test_armv7a_record_report():
    rec_bytes = crash_record(4, 5, 0x01, tlvs=[
        tlv_registers([(15, 0x00010040), (14, 0x00010081), (16, 0x600001D3)]),
        tlv_fault_status([(1, 0x00000805), (3, 0x00000000)])])
    rec, _ = parse_binary(rec_bytes)
    text = crash.format_report(rec, None, None, [])
    assert "DFSR  = 0x00000805" in text and "Translation fault, first level" in text
    assert "write access" in text and "DFAR = 0x00000000" in text
    assert "cpsr" in text


def test_report_labels_heuristics_and_unverified_stack():
    elf = ElfFile(build_elf([("clio_dict", 1, b"")], text_addr=0x08000000, text_size=0x1000))
    stack = tlv_stack(0x20000F00, [0x08000123, 0x20000000, 0x08000122, 0x09000001])
    rec, _ = parse_binary(m4_record(extra=[stack]))
    text = crash.format_report(rec, None, elf, [])
    assert "HEURISTIC: LR-1" in text
    assert "Candidate return addresses from stack snapshot (unverified)" in text
    assert "NOT a verified call stack" in text
    # only odd (Thumb) words inside the executable segment are candidates
    assert "0x08000123" in text and "[sp 0x20000f04]" not in text and "0x09000001" not in text


def test_exc_return_in_lr_is_not_looked_up():
    rec, _ = parse_binary(m4_record(lr=0xFFFFFFF9))
    lks = crash.plan_lookups(rec)
    assert [(l.label, l.lookup) for l in lks] == [("PC", 0x08000100), ("LR", -1)]


def test_imprecise_fault_pc_label():
    rec, _ = parse_binary(crash_record(2, 3, 1, tlvs=[tlv_registers([(15, 0x08000100)]),
                                                      tlv_fault_status([(1, 0x400)])]))
    assert "NOT the faulting instruction" in crash.plan_lookups(rec)[0].note


def test_thumb_bit_cleared_for_lookup():
    rec, _ = parse_binary(m4_record(pc=0x08000101, lr=0x08000201))
    lk = {l.label: l.lookup for l in crash.plan_lookups(rec)}
    assert lk == {"PC": 0x08000100, "LR": 0x08000200, "LR-1": 0x080001FF}


def test_scan_skips_garbage_and_finds_multiple():
    data = b"xxCLCRjunk" + m4_record() + b"\x00\x01" + m4_record(pc=0x08000200)
    recs, errors = crash.scan_binary(data)
    assert [r.pc for r in recs] == [0x08000100, 0x08000200]
    assert len(errors) == 1


def test_crash_embedded_in_capture():
    w = CaptureWriter()
    w.record(8, level=8, args=[("B", m4_record())])
    recs, errors = crash.load_crashes(w.bytes())
    assert len(recs) == 1 and recs[0].pc == 0x08000100


# --- CLI with real toolchains ------------------------------------------------------------------

ARM_SOURCE = r"""
volatile int sink;
__attribute__((noinline)) void fault_here(int *p) { sink = *p; *p = 3; }
__attribute__((noinline)) void caller(int *p) { fault_here(p); sink++; }
int main(void) { caller((int *)0); return 0; }
"""


@pytest.fixture
def arm_elf(tmp_path):
    if not have("arm-none-eabi-gcc"):
        pytest.skip("arm-none-eabi-gcc not installed")
    exe = compile_c(tmp_path, ARM_SOURCE, "arm.elf", "arm-none-eabi-gcc",
                    ["-mcpu=cortex-m4", "-mthumb", "-g", "-O1", "-specs=nosys.specs",
                     "-Wl,--build-id=sha1"])
    syms = {}
    out = subprocess.run(["arm-none-eabi-nm", "-S", str(exe)], capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 4:
            syms[parts[3]] = (int(parts[0], 16), int(parts[1], 16))
    return exe, syms, ElfFile.from_path(str(exe)).build_id()


def test_cli_crash_binary_symbolicated(tmp_path, clio, arm_elf):
    exe, syms, bid = arm_elf
    fh, _ = syms["fault_here"]
    ca, ca_size = syms["caller"]
    # LR: a Thumb return address inside caller (after the call), PC inside fault_here
    stack = tlv_stack(0x20000F00, [(ca + ca_size - 2) | 1, 0x12345678])
    p = tmp_path / "crash.bin"
    p.write_bytes(m4_record(pc=(fh & ~1) + 2, lr=(ca & ~1) + 6 | 1, build_id=bid, extra=[stack]))
    rc, out, err = clio("crash", p, "--elf", exe)
    assert rc == 0, err
    assert "fault_here" in out.split("LR ")[0]
    lr_part = out.split("  LR-1 ")[1].split("Candidate")[0]
    assert "caller" in lr_part and "HEURISTIC" in out
    cand = out.split("Candidate return addresses from stack snapshot (unverified):")[1]
    assert "caller" in cand and "0x12345678" not in cand
    assert "PRECISERR" in out and "BFAR = 0x40001000 (valid" in out

    rc, out2, err = clio("crash", p, "--elf", exe, "--symbolizer", "llvm-symbolizer")
    if have("llvm-symbolizer"):
        assert rc == 0, err
        assert "fault_here" in out2


def test_cli_crash_text_dump(tmp_path, clio, arm_elf):
    exe, syms, _ = arm_elf
    fh, _ = syms["fault_here"]
    dump = ELYSIUM_SAMPLE.replace("08000ABC", f"{fh & ~1:08X}")
    p = tmp_path / "console.log"
    p.write_text("boot ok\r\n" + dump.replace("\n", "\r\n"))
    rc, out, err = clio("crash", p, "--elf", exe)
    assert rc == 0, err
    assert "Crash (text): HardFault" in out and "fault_here" in out
    assert "Device-reported decode:" in out and "FORCED" in out


def test_cli_crash_errors(tmp_path, clio, arm_elf):
    exe, _, bid = arm_elf
    p = tmp_path / "crash.bin"
    p.write_bytes(m4_record(build_id=b"\xee" * 20))
    rc, _, err = clio("crash", p, "--elf", exe)
    assert rc == 1 and "build id mismatch" in err
    rc, out, _ = clio("crash", p, "--elf", exe, "--allow-mismatch")
    assert rc == 0 and "symbols may be wrong" in out

    p.write_bytes(crash_record(5, 14, 1, tlvs=[(3, bid)]))  # aarch64 record vs ARM ELF
    rc, _, err = clio("crash", p, "--elf", exe)
    assert rc == 1 and "is arm, but the crash record is aarch64" in err

    p.write_bytes(m4_record(build_id=bid))
    rc, _, err = clio("crash", p, "--elf", exe, "--toolchain-prefix", "nonexistent-",
                      "--symbolizer", "addr2line")
    assert rc == 1 and "no symbolizer found" in err and "nonexistent-addr2line" in err

    p.write_bytes(b"nothing to see")
    rc, _, err = clio("crash", p)
    assert rc == 1 and "no crash records" in err

    p.write_bytes(m4_record()[:-2])
    rc, _, err = clio("crash", p)
    assert rc == 1 and "truncated" in err

    rc, _, err = clio("crash", tmp_path / "missing.bin")
    assert rc == 1 and "cannot read" in err


def test_cli_crash_without_elf(tmp_path, clio):
    p = tmp_path / "crash.bin"
    p.write_bytes(m4_record())
    rc, out, _ = clio("crash", p)
    assert rc == 0 and "<not symbolicated>" in out and "warning" not in out


def test_x86_64_posix_signal_record():
    rec_bytes = crash_record(6, 9, 1, tlvs=[
        tlv_registers([(16, 0x401136), (7, 0x7FFC0000), (49, 0x10246)]),
        tlv_fault_status([(1, 11), (2, 1), (5, 4)]),
        (8, struct.pack("<QB", 0, 6))])
    rec, _ = parse_binary(rec_bytes)
    assert rec.pc == 0x401136 and rec.registers["rsp"] == 0x7FFC0000
    assert rec.registers["rflags"] == 0x10246
    text = crash.format_report(rec, None, None, [])
    assert "signal 11 (SIGSEGV, Linux numbering)" in text and "si_code = 1" in text
    assert "from si_addr" in text
    # no Thumb adjustment on x86_64
    assert [(l.label, l.lookup) for l in crash.plan_lookups(rec)] == [("PC", 0x401136)]
