# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Compares what the Clio sender sent with what rsyslog parsed.

Sent messages are parsed here independently of Clio's C++ parser, following RFC 5424 section 6.
"""

import datetime
import json
import os
import sys
import time

BOM = b"\xef\xbb\xbf"


def octet_frames(data):
    """RFC 6587 section 3.4.1 octet-counted frames."""
    out, i = [], 0
    while i < len(data):
        sp = data.index(b" ", i)
        n = int(data[i:sp])
        out.append(data[sp + 1 : sp + 1 + n])
        i = sp + 1 + n
    return out


def parse_5424(raw):
    """Minimal RFC 5424 section 6 parser (independent model)."""
    assert raw.startswith(b"<")
    end = raw.index(b">")
    pri = int(raw[1:end])
    rest = raw[end + 1 :]
    version, ts, host, app, procid, msgid, rest = rest.split(b" ", 6)
    assert version == b"1", version
    if rest.startswith(b"-"):
        sd, rest = b"-", rest[1:]
    else:
        i, depth, quoted = 0, 0, False
        while True:
            c = rest[i : i + 1]
            if quoted:
                if c == b"\\":
                    i += 1
                elif c == b'"':
                    quoted = False
            elif c == b'"':
                quoted = True
            elif c == b"]":
                if rest[i + 1 : i + 2] != b"[":
                    i += 1
                    break
            i += 1
        sd, rest = rest[:i], rest[i:]
    msg = rest[1:] if rest.startswith(b" ") else b""
    if msg.startswith(BOM):
        msg = msg[len(BOM) :]
    return {
        "pri": str(pri),
        "timestamp": ts.decode(),
        "hostname": host.decode(),
        "app_name": app.decode(),
        "procid": procid.decode(),
        "msgid": msgid.decode(),
        "structured_data": sd.decode("utf-8"),
        "msg": msg.decode("utf-8"),
    }


def instant(text):
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def main(work):
    sent = []
    for name, transport in (("sent_udp.bin", "udp"), ("sent_tcp.bin", "tcp")):
        with open(os.path.join(work, name), "rb") as f:
            for frame in octet_frames(f.read()):
                fields = parse_5424(frame)
                fields["transport"] = transport
                sent.append(fields)
    path = os.path.join(work, "received.jsonl")
    received = []
    deadline = time.time() + 15
    while time.time() < deadline:
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                received = [json.loads(line) for line in f if line.strip()]
            if len(received) >= len(sent):
                break
        time.sleep(0.1)

    by_key = {}
    for r in received:
        key = ("udp" if r["input"] == "imudp" else "tcp", r["msg"].lstrip("﻿"))
        by_key.setdefault(key, []).append(r)

    failures = 0
    checked = 0
    for s in sent:
        key = (s["transport"], s["msg"])
        got = by_key.get(key)
        if not got:
            print(f"MISSING {s['transport']}: {s['msg']!r}")
            failures += 1
            continue
        r = got.pop(0)
        for field in ("pri", "hostname", "app_name", "procid", "msgid", "structured_data"):
            if r[field] != s[field]:
                print(f"MISMATCH {s['transport']} {field}: sent {s[field]!r} rsyslog {r[field]!r}")
                failures += 1
        if s["timestamp"] != "-":
            if instant(r["timereported"]) != instant(s["timestamp"]):
                print(f"MISMATCH {s['transport']} timestamp: sent {s['timestamp']} "
                      f"rsyslog {r['timereported']}")
                failures += 1
        checked += 1
    extra = sum(len(v) for v in by_key.values())
    if extra:
        print(f"UNEXPECTED: {extra} messages received that were not sent")
        failures += 1
    udp = sum(1 for s in sent if s["transport"] == "udp")
    print(f"rsyslog interop: sent {len(sent)} ({udp} udp, {len(sent) - udp} tcp), "
          f"received {len(received)}, compared {checked}, failures {failures}")
    return 1 if failures or not sent else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
