# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Identities, dictionary entries, ELF section extraction and `clio dict`."""

import json
import struct

import pytest

from conftest import ALL_SITES, BUILD_ID, LOG_LINK, compile_c, have
from clio_tools import identity
from clio_tools.dictionary import (
    Dictionary,
    DictionaryError,
    encode_entry,
    extract_from_elf,
    scan_entries,
)
from clio_tools.elf import ElfFile
from clio_tools.encoder import Site, build_elf, dictionary_blob
from clio_tools.wire import KIND_LOG


@pytest.mark.parametrize("data,h", [(b"", 0x811C9DC5), (b"a", 0xE40C292C), (b"foobar", 0xBF9CF968)])
def test_fnv1a_published_vectors(data, h):
    assert identity.fnv1a32(data) == h


def test_module_id_folding_and_zero_rule():
    h = identity.fnv1a32(b"net")
    assert identity.module_id("net") == ((h >> 16) ^ (h & 0xFFFF))
    # "m10967" hashes to 0xc8b7c8b7, whose fold is 0: the spec maps 0 to 1.
    assert identity.fnv1a32(b"m10967") == 0xC8B7C8B7
    assert identity.module_id("m10967") == 1


def test_event_id_byte_layout():
    manual = bytes([1, 2]) + b"net\x00link up speed={} duplex={}\x00us"
    assert identity.event_id(1, 2, "net", "link up speed={} duplex={}", "us") == identity.fnv1a32(manual)
    # every identity input changes the id
    base = identity.event_id(1, 2, "net", "x", "u")
    assert len({base, identity.event_id(2, 2, "net", "x", "u"), identity.event_id(1, 3, "net", "x", "u"),
                identity.event_id(1, 2, "ne", "x", "u"), identity.event_id(1, 2, "net", "y", "u"),
                identity.event_id(1, 2, "net", "x", "i")}) == 6


def test_entry_byte_layout():
    e = encode_entry(1, 2, "net", "hi {}", "u", file="a.c", line=70000, fields="")
    assert e[:4] == b"CLD1"
    length, kind, level, eid, mid, line, argc = struct.unpack_from("<HBBIHHB", e, 4)
    assert length == len(e) == 17 + len(b"net\x00hi {}\x00a.c\x00u\x00\x00")
    assert (kind, level, line, argc) == (1, 2, 65535, 1)  # line saturates
    assert eid == identity.event_id(1, 2, "net", "hi {}", "u")


def test_extract_dedupes_and_records_build_id(fw):
    elf_path, dict_path = fw
    d = json.loads(dict_path.read_text())
    assert d["build_id"] == BUILD_ID.hex()
    assert len(d["entries"]) == len(ALL_SITES)
    link = [e for e in d["entries"] if e["text"] == LOG_LINK.text][0]
    assert link["locations"] == [{"file": "net.cpp", "line": 10}]
    assert link["id"] == LOG_LINK.event_id and link["signature"] == "us"


def test_dedupe_merges_locations():
    a = Site(KIND_LOG, 2, "m", "same {}", "u", file="a.cpp", line=1)
    b = Site(KIND_LOG, 2, "m", "same {}", "u", file="b.cpp", line=2)
    elf = ElfFile(build_elf([("clio_dict", 1, dictionary_blob([a, b, a]))]))
    d = extract_from_elf(elf)
    (e,) = d.entries.values()
    assert e.locations == [("a.cpp", 1), ("b.cpp", 2)]
    assert d.build_id is None


def test_identity_collision_names_both_sites():
    # Two different identities that hash to the same FNV-1a id (found by birthday search).
    a = Site(KIND_LOG, 2, "net", "msg 522789", "", file="a.cpp", line=11)
    b = Site(KIND_LOG, 2, "net", "msg 739192", "", file="b.cpp", line=22)
    assert a.event_id == b.event_id == 0xDB1E0651
    elf = ElfFile(build_elf([("clio_dict", 1, dictionary_blob([a, b]))]))
    with pytest.raises(DictionaryError) as exc:
        extract_from_elf(elf)
    msg = str(exc.value)
    assert "collision" in msg and "a.cpp:11" in msg and "b.cpp:22" in msg
    assert "msg 522789" in msg and "msg 739192" in msg


def test_wrong_event_id_rejected():
    bad = encode_entry(1, 2, "net", "x", "", file="f.c", line=3, event_id=0x12345678)
    elf = ElfFile(build_elf([("clio_dict", 1, bad)]))
    with pytest.raises(DictionaryError, match="event id mismatch at f.c:3"):
        extract_from_elf(elf)
    assert extract_from_elf(elf, verify=False).get(0x12345678) is not None


def test_wrong_module_id_rejected():
    bad = encode_entry(1, 2, "net", "x", "", module_id_value=7)
    with pytest.raises(DictionaryError, match="module id mismatch"):
        extract_from_elf(ElfFile(build_elf([("clio_dict", 1, bad)])))


@pytest.mark.parametrize("blob,msg", [
    (b"CLD1" + b"\x00" * 5, "truncated header"),
    (b"CLD1" + struct.pack("<H", 200) + b"\x00" * 30, "truncated section"),
    (b"CLD1" + struct.pack("<H", 10) + b"\x00" * 30, "too small"),
    (encode_entry(1, 2, "m", "t", "u")[:-3] + b"\x01\x01\x01", "unterminated"),
    (encode_entry(1, 2, "m", "t", "")[:16] + b"\x02" + encode_entry(1, 2, "m", "t", "")[17:],
     "argc=2"),
])
def test_malformed_entries(blob, msg):
    with pytest.raises(DictionaryError, match=msg):
        scan_entries(blob)


def test_invalid_signature_char():
    e = bytearray(encode_entry(1, 2, "m", "t", "u", event_id=0))
    e[e.index(b"u\x00")] = ord("z")
    with pytest.raises(DictionaryError, match="invalid signature"):
        scan_entries(bytes(e))


def test_elf64_and_padding():
    blob = dictionary_blob(ALL_SITES, align=8)
    for is64 in (False, True):
        elf = ElfFile(build_elf([("clio_dict", 1, blob)], is64=is64, machine=62))
        assert elf.is64 == is64
        assert len(extract_from_elf(elf).entries) == len(ALL_SITES)


def test_elf_reader_agrees_with_pyelftools(tmp_path):
    elftools = pytest.importorskip("elftools.elf.elffile")
    data = build_elf([("clio_dict", 1, dictionary_blob(ALL_SITES))], build_id=BUILD_ID, is64=True)
    p = tmp_path / "x.elf"
    p.write_bytes(data)
    mine = ElfFile(data)
    with open(p, "rb") as f:
        ref = elftools.ELFFile(f)
        sec = ref.get_section_by_name("clio_dict")
        assert sec.data() == mine.section_data(mine.section("clio_dict"))
        note = next(ref.get_section_by_name(".note.gnu.build-id").iter_notes())
        assert note["n_desc"] == BUILD_ID.hex() == mine.build_id().hex()


def test_cli_dict_writes_json(tmp_path, clio):
    elf = tmp_path / "fw.elf"
    elf.write_bytes(build_elf([("clio_dict", 1, dictionary_blob(ALL_SITES))], build_id=BUILD_ID))
    rc, out, err = clio("dict", elf, "-o", tmp_path / "o.json")
    assert rc == 0, err
    d = Dictionary.load(str(tmp_path / "o.json"))
    assert d.build_id == BUILD_ID and len(d.entries) == len(ALL_SITES)
    rc, _, _ = clio("dict", elf)  # default output name
    assert rc == 0 and (tmp_path / "fw.events.json").exists()


def test_cli_dict_errors(tmp_path, clio):
    notelf = tmp_path / "a.bin"
    notelf.write_bytes(b"hello world, not an elf")
    rc, _, err = clio("dict", notelf)
    assert rc == 1 and "not an ELF" in err

    nosec = tmp_path / "b.elf"
    nosec.write_bytes(build_elf([(".text", 1, b"\x00" * 8)]))
    rc, _, err = clio("dict", nosec)
    assert rc == 1 and "no clio_dict section" in err

    data = build_elf([("clio_dict", 1, dictionary_blob(ALL_SITES))])
    elf = ElfFile(data)
    trunc = tmp_path / "c.elf"
    # move the section header table intact but cut the file inside the section contents
    cut = bytearray(data)
    shoff = elf.e_shoff
    # point the section's offset past EOF instead of cutting (keeps headers parseable)
    idx = [s.name for s in elf.sections].index("clio_dict")
    entry = shoff + idx * 40
    struct.pack_into("<I", cut, entry + 16, len(data) - 10)
    trunc.write_bytes(bytes(cut))
    rc, _, err = clio("dict", trunc)
    assert rc == 1 and "truncated" in err

    shortfile = tmp_path / "d.elf"
    shortfile.write_bytes(data[:30])
    rc, _, err = clio("dict", shortfile)
    assert rc == 1 and "truncated ELF header" in err

    rc, _, err = clio("dict", tmp_path / "missing.elf")
    assert rc == 1 and "cannot read" in err

    nobits = tmp_path / "e.elf"
    nobits.write_bytes(build_elf([("clio_dict", 8, b"")]))
    rc, _, err = clio("dict", nobits)
    assert rc == 1 and "NOBITS" in err


def test_dictionary_load_errors(tmp_path):
    p = tmp_path / "x.json"
    p.write_text("{not json")
    with pytest.raises(DictionaryError, match="not a JSON dictionary"):
        Dictionary.load(str(p))
    p.write_text(json.dumps({"format": "other"}))
    with pytest.raises(DictionaryError, match="not a Clio dictionary"):
        Dictionary.load(str(p))
    p.write_text(json.dumps({"format": "clio-dictionary", "version": 1, "entries": [{"id": 1}]}))
    with pytest.raises(DictionaryError, match="malformed dictionary entry"):
        Dictionary.load(str(p))


C_DICT_SOURCE = r"""
#include <stdint.h>
__attribute__((used, section("clio_dict"), aligned(4)))
static const uint8_t entries[] = { %s };
int main(void) { return 0; }
"""


@pytest.mark.parametrize("compiler,flags", [
    ("gcc", ["-Wl,--build-id=sha1"]),
    ("arm-none-eabi-gcc", ["-mcpu=cortex-m4", "-mthumb", "-specs=nosys.specs", "-Wl,--build-id=sha1"]),
])
def test_dict_from_toolchain_built_elf(tmp_path, clio, compiler, flags):
    if not have(compiler):
        pytest.skip(f"{compiler} not installed")
    blob = dictionary_blob(ALL_SITES + [LOG_LINK])
    exe = compile_c(tmp_path, C_DICT_SOURCE % ", ".join(str(b) for b in blob), "fw", compiler, flags)
    rc, _, err = clio("dict", exe, "-o", tmp_path / "fw.json")
    assert rc == 0, err
    d = Dictionary.load(str(tmp_path / "fw.json"))
    assert len(d.entries) == len(ALL_SITES)
    assert d.build_id is not None and len(d.build_id) == 20
    # cross-check the build id against binutils' view of the note
    import subprocess
    tool = "readelf" if compiler == "gcc" else "arm-none-eabi-readelf"
    if have(tool):
        out = subprocess.run([tool, "-n", str(exe)], capture_output=True, text=True).stdout
        assert d.build_id.hex() in out
