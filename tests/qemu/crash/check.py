#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Checks one emulated crash run (UART log) against expectations.

Decodes the hex-transported crash record independently of the C++ code (stdlib only: zlib.crc32,
struct) and compares it with ground truth placed in r4 (SP before the faulting instruction) and r5
(address of the faulting instruction) by the trigger routines.
"""

import argparse
import re
import struct
import sys
import zlib

RE_REGISTER = re.compile(r"^\s+(PC|LR)\s*:\s*([0-9A-Fa-f]{8})\s*$")  # Elysium crash_monitor.py


def records(text):
    out, cur = [], None
    for line in text.splitlines():
        line = line.strip()
        if line == "=== CRASH RECORD BEGIN ===":
            cur = ""
        elif line == "=== CRASH RECORD END ===":
            out.append(bytes.fromhex(cur))
            cur = None
        elif cur is not None:
            cur += line
    return out


def decode(rec):
    if rec[:4] != b"CLCR" or rec[4] != 1:
        raise ValueError("bad magic/version")
    length = struct.unpack_from("<H", rec, 8)[0]
    if length != len(rec):
        raise ValueError(f"length {length} != {len(rec)}")
    if zlib.crc32(rec[:-4]) != struct.unpack_from("<I", rec, length - 4)[0]:
        raise ValueError("crc mismatch")
    d = {"arch": rec[5], "kind": rec[6], "flags": rec[7], "core": rec[10],
         "seq": struct.unpack_from("<I", rec, 12)[0], "regs": {}, "status": {}, "addr": [],
         "tlvs": []}
    pos = 16
    while pos < length - 4:
        t, n = rec[pos], struct.unpack_from("<H", rec, pos + 1)[0]
        v = rec[pos + 3:pos + 3 + n]
        if len(v) != n:
            raise ValueError("tlv overrun")
        d["tlvs"].append(t)
        if t == 1:
            for i in range(0, n, 9):
                d["regs"][v[i]] = struct.unpack_from("<Q", v, i + 1)[0]
        elif t == 2:
            for i in range(0, n, 5):
                d["status"][v[i]] = struct.unpack_from("<I", v, i + 1)[0]
        elif t == 8:
            d["addr"].append((struct.unpack_from("<Q", v)[0], v[8]))
        pos += 3 + n
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--arch", type=int, required=True)
    ap.add_argument("--kind", type=int, required=True)
    ap.add_argument("--fault-name", required=True)
    ap.add_argument("--flags", type=lambda s: int(s, 0), default=0, help="bits that must be set")
    ap.add_argument("--status", action="append", default=[],
                    help="ID:MASK - fault status register ID must have all MASK bits set")
    ap.add_argument("--addr", help="ADDR:SOURCE fault address TLV expected")
    ap.add_argument("--no-addr", action="store_true")
    ap.add_argument("--retained", action="store_true")
    ap.add_argument("--resumed", action="store_true")
    a = ap.parse_args()

    text = open(a.log, encoding="utf-8", errors="replace").read()
    errors = []

    def need(cond, msg):
        if not cond:
            errors.append(msg)

    need("=== CRASH DUMP BEGIN ===" in text and "=== CRASH DUMP END ===" in text, "dump markers")
    need(f"Fault: {a.fault_name}\r" in text or f"Fault: {a.fault_name}\n" in text,
         f"'Fault: {a.fault_name}'")
    need("CLIO-CALLBACK nested=0 store=0" in text, "callback with stored record")
    found = [m.group(1) for m in map(RE_REGISTER.match, text.splitlines()) if m]
    need("PC" in found and "LR" in found, "crash_monitor.py PC/LR regex")

    recs = records(text)
    need(len(recs) >= 1, "hex record present")
    if recs:
        try:
            d = decode(recs[0])
        except ValueError as e:
            errors.append(f"record decode: {e}")
            d = None
        if d:
            regs = d["regs"]
            need(d["arch"] == a.arch, f"arch {d['arch']} != {a.arch}")
            need(d["kind"] == a.kind, f"kind {d['kind']} != {a.kind}")
            need(d["flags"] & a.flags == a.flags, f"flags {d['flags']:#x} lack {a.flags:#x}")
            need(regs.get(13) == regs.get(4), f"SP {regs.get(13, 0):#x} != pre-fault SP (r4) "
                 f"{regs.get(4, 0):#x}")
            need(regs.get(15) == regs.get(5), f"PC {regs.get(15, 0):#x} != fault address (r5) "
                 f"{regs.get(5, 0):#x}")
            for spec in a.status:
                sid, mask = (int(x, 0) for x in spec.split(":"))
                val = d["status"].get(sid)
                need(val is not None and val & mask == mask,
                     f"status {sid} = {val if val is None else hex(val)} lacks {mask:#x}")
            if a.addr:
                addr, src = (int(x, 0) for x in a.addr.split(":"))
                need((addr, src) in d["addr"], f"fault address {d['addr']} lacks {addr:#x}/{src}")
            if a.no_addr:
                need(not d["addr"], f"unexpected fault address {d['addr']}")
            need(7 in d["tlvs"], "stack snapshot TLV")
            print(f"  record: {len(recs[0])} bytes arch={d['arch']} kind={d['kind']} "
                  f"flags={d['flags']:#04x} pc={regs.get(15, 0):#010x} sp={regs.get(13, 0):#010x}"
                  f" addr={[(hex(x), s) for x, s in d['addr']]}")
    if a.retained:
        need("CLIO-RETAINED slot=" in text, "record retained across warm reset")
        need(len(recs) == 2 and recs[0] == recs[1], "retained record identical to captured")
    if a.resumed:
        need("CLIO-RESUMED" in text, "execution resumed after the faulting instruction")

    for e in errors:
        print(f"  FAIL: {e}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
