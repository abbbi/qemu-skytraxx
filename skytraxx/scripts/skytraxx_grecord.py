#!/usr/bin/env python3
"""Skytraxx IGC G-record ("Skytraxx Schluessel") generator / verifier.

Reconstructed from Skytraxx 2.0 Plus firmware V1.94:
    keyfile_skytraxx_schluessel @ 0x8001ece8

The signature is plain MD5 (RFC 1321, unmodified — verified against the
firmware's md5_init/transform @ 0x8001d684/d6b4), so hashlib.md5 reproduces it
exactly. It is taken over:
    1. the fixed seed string  "Skytraxx Schluessel\r\n"
    2. every IGC record line whose type letter is A, H, B or L,
       each terminated with "\r\n".
The 16 digest bytes are written back as one line  "G<32 upper-case hex>".

There is no device secret: every build computes the same value, so this script
reproduces the firmware's G record exactly and can validate a Skytraxx .igc file.

Usage:
    skytraxx_grecord.py sign   flight.igc [-o out.igc]   # append/replace G record
    skytraxx_grecord.py verify flight.igc                # check the G record
    skytraxx_grecord.py digest flight.igc                # just print the G record
"""
from __future__ import annotations

import argparse
import hashlib
import sys

SEED = b"Skytraxx Schluessel\r\n"
SIGNED_RECORDS = (ord("A"), ord("H"), ord("B"), ord("L"))


def compute_grecord(igc_bytes: bytes) -> str:
    """Return the Skytraxx G record line (without trailing CRLF) for an IGC file."""
    md = hashlib.md5()
    md.update(SEED)
    for raw in igc_bytes.split(b"\n"):
        line = raw.rstrip(b"\r")
        if line and line[0] in SIGNED_RECORDS:
            md.update(line + b"\r\n")
    return "G" + md.hexdigest().upper()


def _body_without_grecords(igc_bytes: bytes) -> tuple[bytes, list[str]]:
    """Split file into (non-G content, existing G record lines)."""
    body, grecs = [], []
    for raw in igc_bytes.split(b"\n"):
        line = raw.rstrip(b"\r")
        (grecs if line[:1] == b"G" else body).append(line)
    while body and body[-1] == b"":            # drop trailing blank line
        body.pop()
    return b"\r\n".join(body) + b"\r\n", [g.decode("latin1") for g in grecs if g]


def sign(path: str, out: str | None) -> int:
    body, _ = _body_without_grecords(open(path, "rb").read())
    g = compute_grecord(body)
    dst = out or path
    open(dst, "wb").write(body + g.encode("ascii") + b"\r\n")
    print(f"{dst}: wrote {g}")
    return 0


def verify(path: str) -> int:
    body, existing = _body_without_grecords(open(path, "rb").read())
    expected = compute_grecord(body)
    if not existing:
        print(f"{path}: NO G record present (expected {expected})")
        return 2
    found = existing[-1]
    if found.upper() == expected:
        print(f"{path}: VALID  {expected}")
        return 0
    print(f"{path}: INVALID\n  found:    {found}\n  expected: {expected}")
    return 1


def digest(path: str) -> int:
    body, _ = _body_without_grecords(open(path, "rb").read())
    print(compute_grecord(body))
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Skytraxx IGC G-record tool")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("sign", help="append/replace the G record")
    p.add_argument("igc")
    p.add_argument("-o", "--out", help="write here instead of in place")
    sub.add_parser("verify", help="check the G record").add_argument("igc")
    sub.add_parser("digest", help="print the G record only").add_argument("igc")
    a = ap.parse_args(argv)
    if a.cmd == "sign":
        return sign(a.igc, a.out)
    if a.cmd == "verify":
        return verify(a.igc)
    return digest(a.igc)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
