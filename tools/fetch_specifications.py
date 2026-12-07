#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy
"""Fetch the reference specifications listed in tools/specifications.json.

Documents go to specs/downloads/ (gitignored: they are third-party works and are never
committed). Pinned entries (RFCs) must match the SHA-256 in tools/specifications.lock.json.
Manual entries are listed with the reason they cannot be fetched automatically.

  tools/fetch_specifications.py                 fetch everything automatic, verify pins
  tools/fetch_specifications.py --list          show the manifest
  tools/fetch_specifications.py --update-lock   record current hashes of pinned entries
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "tools" / "specifications.json"
LOCK = ROOT / "tools" / "specifications.lock.json"
DEST = ROOT / "specs" / "downloads"
EXTENSIONS = (".txt", ".pdf", ".proto", ".rst", ".html")


def fetch(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "spec-fetch/1"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--update-lock", action="store_true")
    ap.add_argument("--only", nargs="*", help="ids to fetch")
    args = ap.parse_args()
    specs = json.loads(MANIFEST.read_text())["specifications"]
    lock = json.loads(LOCK.read_text()) if LOCK.exists() else {}

    if args.list:
        for s in specs:
            print(f"{s['id']:24} {s['kind']:6} {s['title']}")
        return 0

    DEST.mkdir(parents=True, exist_ok=True)
    errors = 0
    observed: dict[str, str] = {}
    for s in specs:
        if args.only and s["id"] not in args.only:
            continue
        if s["kind"] != "auto":
            print(f"MANUAL   {s['id']}: {s['blocker']} ({s['url']})")
            continue
        try:
            data = fetch(s["url"])
        except Exception as exc:  # network policy, outage
            print(f"FAILED   {s['id']}: {exc}")
            errors += 1
            continue
        digest = hashlib.sha256(data).hexdigest()
        ext = Path(s["url"].split("?")[0]).suffix
        ext = ext if ext in EXTENSIONS else ".html"
        (DEST / f"{s['id']}{ext}").write_bytes(data)
        observed[s["id"]] = digest
        pinned = lock.get(s["id"])
        if s.get("pin") and not args.update_lock:
            if not pinned:
                print(f"MISSING  {s['id']}: pinned spec missing from {LOCK.relative_to(ROOT)} (run with --update-lock)")
                errors += 1
            elif pinned != digest:
                print(f"MISMATCH {s['id']}: expected {pinned}, got {digest}")
                errors += 1
            else:
                print(f"OK       {s['id']} {len(data)} bytes sha256={digest}")
        else:
            print(f"OK       {s['id']} {len(data)} bytes sha256={digest}")
    (DEST / "fetched.lock.json").write_text(json.dumps(observed, indent=1, sort_keys=True) + "\n")
    if args.update_lock:
        pinned_ids = {s["id"] for s in specs if s.get("pin")}
        LOCK.write_text(json.dumps({k: v for k, v in observed.items() if k in pinned_ids},
                                   indent=1, sort_keys=True) + "\n")
        print(f"wrote {LOCK.relative_to(ROOT)}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
