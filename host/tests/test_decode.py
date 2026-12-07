# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""`clio decode`: rendering, validation, sessions, gaps and timestamps."""

import json

import pytest

from conftest import (
    BUILD_ID,
    DOMAIN_US,
    EVT_BOOT,
    LOG_ALL,
    LOG_LINK,
    LOG_TEMP,
    TRC_WORK,
)
from clio_tools.encoder import CaptureWriter, Domain
from clio_tools.model import SequenceTracker, load_capture
from clio_tools.render import substitute
from clio_tools.wire import KIND_LOG, KIND_TEXT


def write(tmp_path, w, name="cap.bin"):
    p = tmp_path / name
    p.write_bytes(w.bytes() if isinstance(w, CaptureWriter) else w)
    return p


def session(w, build_id=BUILD_ID, domains=(DOMAIN_US,)):
    return w.session(build_id=build_id, domains=domains)


def test_render_all_argument_types(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    w.emit(LOG_LINK, 100, "full", timestamp=1_500_000, core=1, context=9)
    w.emit(LOG_ALL, True, 7, -7, 0.5, 2.25, "str", b"\x01\xab", -3, 0x2000_0000, ord("Z"))
    w.emit(EVT_BOOT, 2, 5)
    rc, out, err = clio("decode", write(tmp_path, w), "-d", d)
    assert rc == 0, err
    lines = out.splitlines()
    assert "session format=1 build_id=" + BUILD_ID.hex() in lines[0]
    assert "1.500000000s@d0" in lines[1] and "c1 ctx=9" in lines[1]
    assert "INFO" in lines[1] and "net: link up speed=100 duplex=full" in lines[1]
    assert "b=true u=7 i=-7 f=0.5 d=2.25 s=str B=01ab e=-3 p=0x20000000 c=Z" in lines[2]
    assert "core: boot reason=2 count=5" in lines[3]
    assert "4 records, 0 corrupted frames, 0 missing" in lines[-1]


def test_placeholder_substitution_rules():
    assert substitute("a {} b {{}} c {}", ["1", "2"]) == ("a 1 b {} c 2", 2, 2)
    assert substitute("x {} {}", ["1"])[0] == "x 1 <missing>"
    assert substitute("no placeholders", ["1"]) == ("no placeholders", 0, 0)


def test_signature_mismatch_reported_not_misrendered(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    # same event id as LOG_LINK but the device sent (i, s) instead of (u, s)
    w.record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
             args=[("i", -5), ("s", "half")])
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    assert "argument types 'is' do not match dictionary signature 'us'" in out
    assert "link up speed=-5" not in out
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d, "--strict")
    assert rc == 3


def test_truncated_record_shows_flag_and_omitted_args(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    w.emit(LOG_TEMP, 1.5, truncated=True)  # last two arguments omitted by the device
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    line = out.splitlines()[1]
    assert "TRUNCATED" in line and "[arguments omitted: truncated]" in line
    assert "temperature 1.5 out of range [<missing>, <missing>]" in line


def test_unknown_event_id(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    w.record(KIND_LOG, event_id=0xABCDEF01, args=[("u", 1)])
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    assert "<unknown event id 0xabcdef01 kind=log> 1" in out


def test_text_record_without_dictionary(tmp_path, clio):
    w = CaptureWriter()
    w.record(KIND_TEXT, args=[("s", "printf output\n")])
    rc, out, _ = clio("decode", write(tmp_path, w))
    assert "printf output" in out
    assert "no session record" in out


def test_build_id_mismatch_is_error(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w, build_id=b"\x00" * 20)
    w.emit(LOG_LINK, 1, "x")
    cap = write(tmp_path, w)
    rc, _, err = clio("decode", cap, "-d", d)
    assert rc == 1 and "does not match dictionary build id" in err
    rc, out, err = clio("decode", cap, "-d", d, "--allow-mismatch")
    assert rc == 0 and "link up" in out and "warning" in err


def test_elf_build_id_checked_against_dictionary(tmp_path, fw, clio):
    elf, d = fw
    w = CaptureWriter()
    session(w)
    w.emit(LOG_LINK, 1, "x")
    cap = write(tmp_path, w)
    rc, out, _ = clio("decode", cap, "-d", d, "--elf", elf)
    assert rc == 0
    rc, out, _ = clio("decode", cap, "--elf", elf)  # dictionary extracted from the ELF
    assert rc == 0 and "link up speed=1" in out
    other = json.loads(d.read_text())
    other["build_id"] = "00" * 20
    d2 = tmp_path / "other.json"
    d2.write_text(json.dumps(other))
    rc, _, err = clio("decode", cap, "-d", d2, "--elf", elf)
    assert rc == 1 and "differs from dictionary build id" in err


def test_raw_stream_without_capture_header(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter(capture_header=False)
    session(w)
    w.emit(LOG_LINK, 3, "x")
    rc, out, _ = clio("decode", write(tmp_path, b"noise" + w.bytes()), "-d", d)
    # leading noise has no delimiter in front of the first frame, so that frame is lost
    assert "link up speed=3" in out and "1 corrupted frames" in out
    rc, out, _ = clio("decode", write(tmp_path, b"noise\x00" + w.bytes()), "-d", d)
    assert "session format=1" in out and "1 corrupted frames" in out


def test_corruption_counted_and_later_frames_survive(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    for i in range(5):
        w.emit(LOG_LINK, i, "x")
    data = bytearray(w.bytes())
    # flip a byte inside the third log frame
    frames = w.frames
    off = 8 + sum(len(f) for f in frames[:3]) + 4
    data[off] ^= 0x55
    rc, out, _ = clio("decode", write(tmp_path, bytes(data)), "-d", d, "--format", "json")
    doc = json.loads(out)
    assert doc["stream"]["corrupted"] == 1
    assert [r["args"][0]["value"] for r in doc["records"][1:]] == [0, 1, 3, 4]
    # the lost record also shows up as a sequence gap
    assert doc["gaps"] == [{"session": 0, "first": 3, "last": 3, "count": 1}]


def test_gap_detection_with_reordering():
    t = SequenceTracker(0, window=4)
    for s in [0, 1, 3, 2, 4, 6, 5, 9, 10]:
        t.push(s)
    t.finish()
    assert [(g.first_missing, g.last_missing) for g in t.gaps] == [(7, 8)]
    assert t.max_reorder == 1


def test_gap_window_zero_reports_reorder_as_gap_then_late():
    t = SequenceTracker(0, window=0)
    for s in [0, 2, 1, 3]:
        t.push(s)
    t.finish()
    assert t.gaps == [] and t.late == 1


def test_sequence_wrap_is_not_a_gap():
    t = SequenceTracker(0, window=8)
    for s in [0xFFFFFFFE, 0xFFFFFFFF, 0, 1, 3]:
        t.push(s)
    t.finish()
    assert [(g.first_missing & 0xFFFFFFFF, g.count) for g in t.gaps] == [(2, 1)]


def test_duplicates_counted():
    t = SequenceTracker(0, window=2)
    for s in [0, 1, 1, 2, 2, 3]:
        t.push(s)
    t.finish()
    assert t.duplicates == 2 and t.gaps == []


def test_gaps_reset_per_session(tmp_path):
    w = CaptureWriter()
    session(w)
    w.emit(LOG_LINK, 1, "a")
    w.skip(5)
    w.emit(LOG_LINK, 2, "b")
    w.sequence = 0  # reboot: new session restarts numbering
    session(w)
    w.emit(LOG_LINK, 3, "c")
    cap = load_capture(w.bytes())
    assert [(g.session, g.count) for g in cap.gaps] == [(0, 5)]
    assert len(cap.sessions) == 2


def test_no_session_means_raw_ticks(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    w.emit(LOG_LINK, 1, "x", timestamp=123456, clock_domain=2)
    rc, out, err = clio("decode", write(tmp_path, w), "-d", d)
    assert "ticks=123456@d2" in out and "no session record" in out
    assert "no session record" in err  # build-id check could not be done


def test_unknown_frequency_means_raw_ticks(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w, domains=[Domain(0, 0, 3, 64, 0)])
    w.emit(LOG_LINK, 1, "x", timestamp=777)
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    assert "ticks=777@d0" in out
    assert "s@d0" not in out.splitlines()[1]


def test_realtime_domain_gives_utc(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w, domains=[Domain(1, 2, 0, 64, 1_000_000_000)])
    w.emit(LOG_LINK, 1, "x", timestamp=1_700_000_000_123_456_789, clock_domain=1)
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    assert "2023-11-14T22:13:20.123456789Z (unsynchronised)" in out


def test_counter_rollover_extension(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w, domains=[Domain(0, 1, 1, 16, 1000)])
    w.emit(LOG_LINK, 1, "x", timestamp=65000)
    w.emit(LOG_LINK, 2, "x", timestamp=200)  # wrapped: 65536 + 200
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    lines = out.splitlines()
    assert "65.000000000s@d0" in lines[1] and "65.736000000s@d0" in lines[2]


def test_json_output_structure(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    w.emit(LOG_LINK, 1, "x", timestamp=10)
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d, "--format", "json")
    doc = json.loads(out)
    r = doc["records"][1]
    assert r["text"] == "link up speed=1 duplex=x"
    assert r["timestamp"]["seconds"] == pytest.approx(10e-6)
    assert r["args"] == [{"type": "u", "value": 1}, {"type": "s", "value": "x"}]
    assert doc["sessions"][0]["clock_domains"][0]["frequency_hz"] == 1_000_000


def test_malformed_session_record_reported(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    w.record(7, args=[("u", 1), ("u", 2)])  # build id must be B
    rc, out, _ = clio("analyse", write(tmp_path, w), "-d", d)
    assert "malformed session record" in out


def test_decode_input_errors(tmp_path, fw, clio):
    _, d = fw
    rc, _, err = clio("decode", tmp_path / "nope.bin", "-d", d)
    assert rc == 1 and "cannot read" in err
    empty = tmp_path / "empty.bin"
    empty.write_bytes(b"")
    rc, _, err = clio("decode", empty, "-d", d)
    assert rc == 1 and "empty" in err
    junk = tmp_path / "junk.bin"
    junk.write_bytes(b"\x01\x02\x03")
    rc, _, err = clio("decode", junk, "-d", d)
    assert rc == 1 and "no frames" in err
    rc, _, err = clio("decode", junk, "-d", tmp_path / "missing.json")
    assert rc == 1 and "cannot read" in err


def test_output_file(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    out = tmp_path / "out.txt"
    rc, stdout, _ = clio("decode", write(tmp_path, w), "-d", d, "-o", out)
    assert rc == 0 and stdout == "" and "session" in out.read_text()


def test_trace_record_rendering(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    w.trace(TRC_WORK, 1, ("u", 5), ("u", 0))
    w.trace(TRC_WORK, 18, ("u", 3), ("s", "idle"), ("u", 0))
    w.trace(TRC_WORK, 2, ("s", "bad"))
    rc, out, _ = clio("decode", write(tmp_path, w), "-d", d)
    lines = out.splitlines()
    assert "trace span_begin work span_id=5 parent_span_id=0" in lines[1]
    assert "trace task_create work task_id=3 name=idle priority=0" in lines[2]
    assert "arguments 's', expected 'u'" in lines[3]


def test_strict_flags_corruption(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    session(w)
    data = w.bytes() + b"\x05\x01\x02\x03\x04\x00"
    rc, out, _ = clio("decode", write(tmp_path, data), "-d", d, "--strict")
    assert rc == 3 and "corrupted frame at offset" in out
