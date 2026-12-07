# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Cross-check against the C++ library: a capture and dictionary produced by the real device code
are decoded by the independently written host decoder. Skipped when g++ or sources are missing."""

import glob
import os
import subprocess

import pytest

from conftest import REPO_DIR, have
from clio_tools import identity
from clio_tools.dictionary import Dictionary

SRC = os.path.join(REPO_DIR, "src")
SOURCES = [os.path.join(SRC, "core", "core.cpp"), os.path.join(SRC, "core", "wire.cpp"),
           os.path.join(SRC, "log", "logger.cpp")] + glob.glob(os.path.join(SRC, "core", "src", "*.cpp"))


@pytest.fixture(scope="module")
def cpp_capture(tmp_path_factory):
    if not have("g++") or not all(os.path.exists(s) for s in SOURCES):
        pytest.skip("g++ or Clio C++ sources not available")
    tmp = tmp_path_factory.mktemp("cpp")
    exe = tmp / "fixture"
    cmd = ["g++", "-std=c++20", "-O1", "-fno-exceptions", "-fno-rtti", "-Wl,--build-id=sha1",
           "-I", os.path.join(SRC, "core", "include"), "-I", os.path.join(SRC, "buffer", "include"),
           "-I", os.path.join(SRC, "log", "include"),
           os.path.join(os.path.dirname(__file__), "cpp", "interop_fixture.cpp"), *SOURCES,
           "-o", str(exe)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        pytest.skip(f"C++ fixture does not build against the current tree:\n{res.stderr[-2000:]}")
    cap = tmp / "cap.bin"
    subprocess.run([str(exe), str(cap)], check=True)
    return exe, cap, tmp


def test_dictionary_ids_match_device(cpp_capture, clio):
    exe, cap, tmp = cpp_capture
    rc, _, err = clio("dict", exe, "-o", tmp / "d.json")  # verifies every id with FNV-1a
    assert rc == 0, err
    d = Dictionary.load(str(tmp / "d.json"))
    texts = {e.text: e for e in d.entries.values()}
    e = texts["link up speed={} duplex={}"]
    assert (e.kind, e.level, e.module, e.signature) == (1, 2, "storage", "us")
    assert e.module_id == identity.module_id("storage")
    ev = texts["storage_write_started"]
    assert ev.kind == 2 and ev.signature == "ui" and ev.fields == ["size", "block"]
    assert texts["ptr {} ch {} big {} neg {}"].signature == "pcui"
    assert d.build_id is not None


def test_device_capture_decodes(cpp_capture, clio):
    exe, cap, tmp = cpp_capture
    clio("dict", exe, "-o", tmp / "d.json")
    rc, out, err = clio("decode", cap, "-d", tmp / "d.json", "--format", "json", "--strict")
    import json
    doc = json.loads(out)
    assert doc["stream"]["corrupted"] == 0 and doc["gaps"] == []
    texts = [r["text"] for r in doc["records"]]
    assert texts[0] == "link up speed=100 duplex=full"
    assert texts[1] == "temp 1.5 delta -2 ok true"
    assert texts[2] == "ptr 0x1234 ch x big 18446744073709551615 neg -9223372036854775808"
    assert texts[3] == "storage_write_started size=512 block=-3"
    assert texts[4].startswith("dbl 2.25 str a string that")
    assert doc["records"][4]["truncated"] is True
    assert texts[5] == "braces {} literal and 7"
    assert texts[6] == "no args"
    r0 = doc["records"][0]
    assert r0["context"] == 7 and r0["core"] == 1 and r0["timestamp"]["ticks"] == 1250
    assert [r["sequence"] for r in doc["records"]] == list(range(7))
    assert all(not r["issues"] for r in doc["records"]), [r["issues"] for r in doc["records"]]
    # no session record from this fixture: the build id cannot be checked, which is reported
    assert "no session record" in err


CRASH_SOURCES = [os.path.join(SRC, "crash", "record.cpp"), os.path.join(SRC, "core", "core.cpp"),
                 os.path.join(SRC, "core", "wire.cpp")]


@pytest.fixture(scope="module")
def crash_fixture(tmp_path_factory):
    if not have("g++") or not all(os.path.exists(s) for s in CRASH_SOURCES):
        pytest.skip("g++ or crash module sources not available")
    tmp = tmp_path_factory.mktemp("crash")
    exe = tmp / "crash_fixture"
    cmd = ["g++", "-std=c++20", "-O1", "-fno-exceptions", "-fno-rtti",
           "-I", os.path.join(SRC, "core", "include"), "-I", os.path.join(SRC, "crash", "include"),
           os.path.join(os.path.dirname(__file__), "cpp", "crash_fixture.cpp"), *CRASH_SOURCES,
           "-o", str(exe)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        pytest.skip(f"crash fixture does not build against the current tree:\n{res.stderr[-2000:]}")
    return exe, tmp


def test_device_crash_record_parses(crash_fixture):
    from clio_tools import crash
    exe, tmp = crash_fixture
    out = tmp / "rec.bin"
    subprocess.run([str(exe), "write", str(out)], check=True)
    rec, end = crash.parse_binary(out.read_bytes())
    assert end == len(out.read_bytes())
    assert (rec.arch_name, rec.fault_name, rec.core, rec.sequence) == ("armv7e-m", "busfault", 1, 42)
    assert rec.flag_names == ["frame_valid", "nested"]
    assert rec.pc == 0x08000134 and rec.lr == 0x08000201 and rec.registers["xpsr"] == 0x61000000
    assert rec.fault_regs == {"cfsr": 0x8200, "bfar": 0x40001000}
    assert rec.build_id == bytes(range(1, 9)) and rec.fault_address == (0x40001000, "BFAR")
    assert rec.nested == {"depth": 1, "fault_kind": "hardfault", "pc": 0x08000300}
    assert rec.notes == ["interop"]


def test_host_encoded_crash_record_validates_on_device(crash_fixture):
    from clio_tools.encoder import crash_record, tlv_fault_status, tlv_registers, tlv_stack
    exe, tmp = crash_fixture
    good = crash_record(3, 1, 0x11, core=0, sequence=3, tlvs=[
        tlv_registers([(15, 0x08000100), (14, 0x08000201)]), tlv_fault_status([(1, 0x8200)]),
        (3, b"\x01" * 20), (5, b"\x04\x00\x00\x00worker"), tlv_stack(0x20000000, [1, 2, 3]),
        (11, b"note")])
    bad = good[:-1] + bytes([good[-1] ^ 1])
    results = []
    for name, data in (("good", good), ("bad", bad)):
        p = tmp / name
        p.write_bytes(data)
        results.append(subprocess.run([str(exe), "validate", str(p)], capture_output=True,
                                      text=True, check=True).stdout.strip())
    assert results == ["0", "5"]  # status::ok, status::corrupt
