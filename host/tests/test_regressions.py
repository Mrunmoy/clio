# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Regression tests for trace_export, crash, render, model, wire, and CLI fixes."""

from __future__ import annotations

import json
import struct

import pytest

from conftest import BUILD_ID, DOMAIN_US, MET_TEMP, TRC_WORK
from clio_tools import crash
from clio_tools.dictionary import Dictionary, Entry as DictEntry
from clio_tools.elf import EM_ARM, ElfFile
from clio_tools.encoder import (
    CaptureWriter,
    Domain,
    build_elf,
    crash_record,
    tlv_registers,
    tlv_stack,
)
from clio_tools.model import ClockDomain, Entry, Session, format_time, load_capture
from clio_tools.render import render, substitute
from clio_tools.trace_export import ExportError, _ctf_value, to_chrome, to_ctf
from clio_tools.wire import (
    Arg,
    FrameDecoder,
    KIND_LOG,
    Record,
    TAG_ENUM,
    TAG_POINTER,
    TAG_SIGNED,
    TAG_STRING,
    TAG_UNSIGNED,
    encode_record,
)


# --- trace_export.py regressions ---------------------------------------------------------------


def test_trace_chrome_handles_mismatched_arg_types_and_bytes():
    """Non-unsigned args on op 5/6/18/20/21 and bytes args everywhere must not crash."""
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    # op 5/6 with bytes & str (previously crashed hex(vals[0]))
    w.trace(TRC_WORK, 5, ("B", b"\x01\x02"), timestamp=10, core=0, context=1)
    w.trace(TRC_WORK, 6, ("s", "not-an-int"), timestamp=11, core=0, context=1)
    # op 20/21 with bytes & str (previously crashed IRQ_TID_BASE + vals[0])
    w.trace(TRC_WORK, 20, ("B", b"\x05"), timestamp=12, core=0, context=1)
    w.trace(TRC_WORK, 21, ("s", "irq5"), timestamp=13, core=0, context=1)
    # op 18 with str task_id (previously crashed sorted(tids.items()))
    w.trace(TRC_WORK, 18, ("s", "bad_tid"), ("B", b"\xab\xcd"), timestamp=14, core=0, context=1)
    # op 1/2/4/16/17 with bytes args (previously crashed json.dumps)
    w.trace(TRC_WORK, 1, ("B", b"\xaa"), ("B", b"\xbb"), timestamp=15, core=0, context=1)
    w.trace(TRC_WORK, 2, ("B", b"\xaa"), timestamp=16, core=0, context=1)
    w.trace(TRC_WORK, 4, ("B", b"\xcc"), timestamp=17, core=0, context=1)
    w.trace(TRC_WORK, 16, ("B", b"\xdd"), timestamp=18, core=0, context=1)
    w.trace(TRC_WORK, 17, ("B", b"\xdd"), ("B", b"\xee"), timestamp=19, core=0, context=1)
    # scalar metric with bytes value (previously crashed json.dumps)
    w.metric(MET_TEMP, 3, ("B", b"\x12\x34"), ("u", 0), timestamp=20, core=0)

    cap = load_capture(w.bytes())
    doc = to_chrome(cap, None)
    serialized = json.dumps(doc)
    assert isinstance(serialized, str) and len(doc["traceEvents"]) > 0


def test_trace_ctf_guards_tick_overflow_and_int64_overflow(tmp_path):
    """to_ctf skips ticks >= 2**64 cleanly and _ctf_value raises ExportError on int64 overflow."""
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w.trace(TRC_WORK, 3, ("u", 1), timestamp=100, core=0)
    w.trace(TRC_WORK, 3, ("u", 2), timestamp=200, core=0)
    cap = load_capture(w.bytes())
    # Force an extended tick >= 2**64 (e.g. after rollover extension)
    cap.entries[-1].ticks = 1 << 64

    info = to_ctf(cap, None, str(tmp_path / "ctf"))
    assert info["events"] == 1
    assert info["skipped_overflow_time"] == 1

    with pytest.raises(ExportError, match="out of range"):
        _ctf_value("int64_t", 1 << 63)
    with pytest.raises(ExportError, match="out of range"):
        _ctf_value("int64_t", -(1 << 63) - 1)
    with pytest.raises(ExportError, match="not an integer"):
        _ctf_value("uint64_t", "abc")


# --- crash.py & cli.py regressions -------------------------------------------------------------


def test_crash_all_lookup_addresses_never_negative():
    """code_address(rec, v) == 0 must never yield -1 in all_lookup_addresses()."""
    # Executable PT_LOAD segment starting at address 0 on ARMv7-M
    elf_bytes = build_elf([], machine=EM_ARM, is64=False, text_addr=0x0, text_size=0x100)
    elf = ElfFile(elf_bytes, "zero.elf")
    # Stack word 0x00000001 has Thumb bit set, so code_address(rec, 1) == 0.
    raw = crash_record(
        arch=2,
        fault_kind=1,
        tlvs=[
            tlv_registers([(15, 0x00000001), (14, 0x00000001)]),
            tlv_stack(0x20000000, [0x00000001, 0x00000011]),
        ],
    )
    rec, _ = crash.parse_binary(raw)
    addrs = crash.all_lookup_addresses(rec, elf)
    assert all(a >= 0 for a in addrs), f"negative lookup address in {addrs}"
    assert 0 in addrs
    assert 0x10 - 1 in addrs


def test_crash_cli_format_json_binary_and_text(tmp_path, clio):
    raw = crash_record(
        arch=2,
        fault_kind=1,
        flags=1,
        core=0,
        sequence=7,
        tlvs=[
            tlv_registers([(15, 0x08000101), (14, 0x08000205), (13, 0x20000400)]),
        ],
    )
    bin_path = tmp_path / "crash.clcr"
    bin_path.write_bytes(raw)

    rc, out, err = clio("crash", bin_path, "--format", "json")
    assert rc == 0, err
    doc = json.loads(out)
    assert doc["errors"] == []
    assert len(doc["crashes"]) == 1
    c = doc["crashes"][0]
    assert c["source"] == "binary"
    assert c["arch_name"] == "armv7-m"
    assert c["fault_name"] == "hardfault"
    assert c["registers"]["pc"] == 0x08000101
    assert any(lk["label"] == "PC" and lk["lookup"] == 0x08000100 for lk in c["lookups"])

    txt_path = tmp_path / "dump.txt"
    txt_path.write_text(
        "=== CRASH DUMP BEGIN ===\n"
        "Fault: HardFault\n"
        "Registers:\n"
        "  PC  : 08000ABC\n"
        "Fault Status:\n"
        "  CFSR : 00008200\n"
        "=== CRASH DUMP END ===\n"
    )
    rc, out, err = clio("crash", txt_path, "--format", "json")
    assert rc == 0, err
    doc2 = json.loads(out)
    assert len(doc2["crashes"]) == 1
    assert doc2["crashes"][0]["source"] == "text"
    assert doc2["crashes"][0]["registers"]["pc"] == 0x08000ABC
    assert any("PRECISERR" in line for line in doc2["crashes"][0]["fault_status"])


def test_trace_cli_strict_exit_codes(tmp_path, fw, clio):
    _, d = fw
    # 1. Clean capture -> exit 0
    w_clean = CaptureWriter()
    w_clean.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w_clean.trace(TRC_WORK, 1, ("u", 1), ("u", 0), timestamp=10, core=0)
    w_clean.trace(TRC_WORK, 2, ("u", 1), timestamp=20, core=0)
    p_clean = tmp_path / "clean.cap"
    p_clean.write_bytes(w_clean.bytes())
    rc, _, err = clio("trace", p_clean, "-d", d, "--format", "chrome", "-o", tmp_path / "c.json", "--strict")
    assert rc == 0, err
    rc, _, err = clio("trace", p_clean, "-d", d, "--format", "ctf", "-o", tmp_path / "ctf_clean", "--strict")
    assert rc == 0, err

    # 2. Incomplete span -> exit 3 (chrome and ctf)
    w_inc = CaptureWriter()
    w_inc.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w_inc.trace(TRC_WORK, 1, ("u", 42), ("u", 0), timestamp=10, core=0)
    p_inc = tmp_path / "inc.cap"
    p_inc.write_bytes(w_inc.bytes())
    rc, _, _ = clio("trace", p_inc, "-d", d, "--format", "chrome", "-o", tmp_path / "i.json", "--strict")
    assert rc == 3
    rc, _, _ = clio("trace", p_inc, "-d", d, "--format", "ctf", "-o", tmp_path / "ctf_inc", "--strict")
    assert rc == 3

    # 3. Orphan span end -> exit 3
    w_orp = CaptureWriter()
    w_orp.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w_orp.trace(TRC_WORK, 2, ("u", 99), timestamp=10, core=0)
    p_orp = tmp_path / "orp.cap"
    p_orp.write_bytes(w_orp.bytes())
    rc, _, _ = clio("trace", p_orp, "-d", d, "--format", "chrome", "-o", tmp_path / "o.json", "--strict")
    assert rc == 3

    # 4. Sequence gap -> exit 3
    w_gap = CaptureWriter()
    w_gap.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w_gap.trace(TRC_WORK, 3, ("u", 1), timestamp=10, core=0, sequence=1)
    w_gap.trace(TRC_WORK, 3, ("u", 2), timestamp=20, core=0, sequence=5)
    p_gap = tmp_path / "gap.cap"
    p_gap.write_bytes(w_gap.bytes())
    rc, _, _ = clio("trace", p_gap, "-d", d, "--format", "chrome", "-o", tmp_path / "g.json", "--strict")
    assert rc == 3

    # 5. Corrupted frame -> exit 3
    p_corrupt = tmp_path / "corrupt.cap"
    p_corrupt.write_bytes(w_clean.bytes() + b"\x05\x01\x02\x00")
    rc, _, _ = clio("trace", p_corrupt, "-d", d, "--format", "chrome", "-o", tmp_path / "x.json", "--strict")
    assert rc == 3


# --- render.py, model.py, wire.py regressions --------------------------------------------------


def test_render_substitute_hex_specifiers():
    args = [
        Arg(TAG_UNSIGNED, 0xABCD),
        Arg(TAG_UNSIGNED, 0xABCD),
        Arg(TAG_UNSIGNED, 0xABCD),
        Arg(TAG_UNSIGNED, 0xABCD),
        Arg(TAG_SIGNED, -1),
        Arg(TAG_POINTER, 0x20001000),
        Arg(TAG_ENUM, 15),
        Arg(TAG_STRING, "hello"),
    ]
    vals = [str(a.value) for a in args]
    text, ph, used = substitute(
        "a={:x} b={:X} c={:#x} d={:#X} e={:#x} f={:X} g={:#x} h={:x} {{lit}}",
        vals,
        args,
    )
    assert ph == 8 and used == 8
    assert text == (
        "a=abcd b=ABCD c=0xabcd d=0XABCD "
        "e=0xffffffffffffffff f=20001000 g=0xf h=hello {lit}"
    )

    # Direct substitute() call without args still formats integer strings
    t2, ph2, u2 = substitute("v={:#x} w={:X}", ["255", "16"])
    assert (t2, ph2, u2) == ("v=0xff w=10", 2, 2)

    # End-to-end through render()
    de = DictEntry(
        kind=KIND_LOG,
        level=2,
        event_id=1,
        module_id=1,
        argc=2,
        module="net",
        text="addr={:#x} mask={:X}",
        signature="uu",
        fields=[],
    )
    d = Dictionary(entries={1: de})
    rec = Record(KIND_LOG, 0, 2, 1, 1, 0, [Arg(TAG_UNSIGNED, 0xCAFE), Arg(TAG_UNSIGNED, 0xFF)])
    rr = render(Entry(0, rec, None, None), d)
    assert rr.text == "addr=0xcafe mask=FF"


def test_model_format_time_out_of_range_unix():
    dom = ClockDomain(id=0, kind=2, sync=1, counter_bits=64, frequency_hz=1_000_000_000, uncertainty_ns=0)
    sess = Session(0, 1, b"", 0, {0: dom}, 0)
    huge_ns = 10**22  # > year 9999 -> overflows datetime.fromtimestamp()
    rec = Record(KIND_LOG, 1, 2, 0, 0, 0, [], timestamp=huge_ns, clock_domain=0)
    out = format_time(sess, rec, huge_ns)
    assert "out-of-range unix time" in out

    out_neg = format_time(sess, rec, -huge_ns)
    assert "out-of-range unix time" in out_neg


def test_wire_frame_decoder_preserves_incomplete_tail_on_overflow():
    dec = FrameDecoder(max_frame=16)
    items = list(dec.feed(b"\x01" * 25))
    assert items == []
    assert dec.pending == 25
    dec.finish()
    assert dec.stats.incomplete_tail == 25
    assert dec.pending == 0
