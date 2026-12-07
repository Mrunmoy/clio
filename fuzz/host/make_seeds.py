# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Writes the small seed corpus under corpus/<harness>/ (deterministic)."""

import os
import struct

import _common  # noqa: F401
from clio_tools.encoder import (CaptureWriter, Domain, Site, build_elf, crash_record,
                                dictionary_blob, tlv_fault_status, tlv_registers, tlv_stack)
from clio_tools.wire import encode_record

HERE = os.path.dirname(os.path.abspath(__file__))
LOG = Site(1, 2, "m", "a={} b={} c={}", "usi")
TP = Site(4, 2, "m", "tp", "")
MET = Site(5, 2, "m", "metric", "", fields="ms")


def write(harness, name, data):
    d = os.path.join(HERE, "corpus", harness)
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, name), "wb") as f:
        f.write(data)


def main():
    w = CaptureWriter()
    w.session(build_id=b"\x01" * 20, domains=[Domain(0, 1, 1, 16, 1000)])
    w.emit(LOG, 1, "x", -1, timestamp=5, core=0, context=1)
    w.skip(2)
    w.trace(TP, 1, ("u", 1), ("u", 0), timestamp=6, core=0)
    w.trace(TP, 2, ("u", 1), timestamp=7, core=0)
    w.histogram(MET, 3, 10, [(5, 2), ((1 << 63) - 1, 1)], timestamp=8)
    w.loss([(3, 2)], timestamp=9)
    write("frame", "capture", w.bytes())
    write("frame", "raw", CaptureWriter(capture_header=False).session().bytes())
    write("record", "log", encode_record(1, args=[("u", 1), ("s", "x"), ("i", -1)], timestamp=1,
                                         context=2, core=3))
    write("record", "all_types", encode_record(3, args=[("b", 1), ("f", 1.0), ("d", 2.0), ("B", b"\x00"),
                                                       ("e", -2), ("p", 4), ("c", 65)]))
    m4 = crash_record(3, 1, 0x31, tlvs=[tlv_registers([(15, 0x08000100), (14, 0x08000201)]),
                                        tlv_fault_status([(1, 0x8200), (4, 0x40000000)]),
                                        (3, b"\x01" * 20), tlv_stack(0x20000000, [0x08000101, 7]),
                                        (9, struct.pack("<BBQ", 1, 3, 0x08000002)), (11, b"n")])
    write("crash", "m4", m4)
    write("crash", "a9", crash_record(4, 5, 1, tlvs=[tlv_registers([(15, 0x100)]),
                                                     tlv_fault_status([(1, 0x805), (3, 0)])]))
    write("crash", "text", b"T  PC  : 08000ABC\n  LR  : 08000A34\nFault Status:\n  CFSR : 00008200\n"
                           b"Stack: base=20000400 size=00000400\n=== CRASH DUMP END ===\n")
    blob = dictionary_blob([LOG, TP, MET])
    write("dict", "elf32", build_elf([("clio_dict", 1, blob)], build_id=b"\x02" * 20))
    write("dict", "elf64", build_elf([("clio_dict", 1, blob)], is64=True, machine=62))
    write("dict", "entries", blob)


if __name__ == "__main__":
    main()
