#!/usr/bin/env python3
"""Extract the flight recording from a Skytraxx SD image.

Primary path: copy the newest .igc under FLIGHTS/ out of the FAT image with
mtools and verify it has A/B/G records.

Fallback: the firmware writes IGC B-records into the file's data clusters
but only updates the directory entry (file size) and writes the header +
G-record signature when it CLOSES the file on landing. If the directory
entry is still 0 bytes (e.g. the known recording hang, see README), scrape
the raw B-records straight out of the image so the recorded track is at
least visible.

Usage: igc_extract.py <sdimage> [--out dir]
"""
import argparse
import os
import re
import subprocess
import sys


def mdir_igc(img):
    """Return list of (path, size) for *.igc under ::/FLIGHTS, recursively."""
    out = []
    try:
        r = subprocess.run(["mdir", "-/", "-i", img, "::/FLIGHTS"],
                           capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as e:
        print("mdir failed:", e, file=sys.stderr)
        return out
    cur = "::/FLIGHTS"
    for line in r.stdout.splitlines():
        m = re.match(r"Directory for (\S+)", line)
        if m:
            cur = m.group(1)
            continue
        # long-name listing: "<short>  IGC   <size> <date> <time>  <longname>"
        m = re.search(r"\s(\d+)\s+\d{4}-\d\d-\d\d.*\s(\S+\.igc)\s*$", line,
                     re.IGNORECASE)
        if m:
            out.append((cur.rstrip("/") + "/" + m.group(2), int(m.group(1))))
    return out


def scrape_brecords(img, limit=200000):
    """Pull raw IGC B-records out of the raw image (fallback)."""
    recs = []
    pat = re.compile(rb"B\d{6}\d{7}[NS]\d{8}[EW][AV]\d{5}\d{5}")
    with open(img, "rb") as f:
        import mmap
        mm = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
        for m in pat.finditer(mm):
            recs.append(m.group(0).decode("latin1"))
            if len(recs) >= limit:
                break
        mm.close()
    # de-duplicate (the firmware may double-buffer) keeping order
    seen, uniq = set(), []
    for r in recs:
        if r not in seen:
            seen.add(r)
            uniq.append(r)
    return uniq


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--out", default=".")
    a = ap.parse_args()

    entries = mdir_igc(a.image)
    nonzero = [e for e in entries if e[1] > 0]
    print("IGC files on card:", entries or "(none)")

    if nonzero:
        path, size = max(nonzero, key=lambda e: e[1])
        name = os.path.basename(path)
        dst = os.path.join(a.out, name)
        subprocess.run(["mcopy", "-n", "-i", a.image, path, dst], check=True)
        text = open(dst, errors="replace").read()
        print("extracted %s (%d bytes)" % (dst, size))
        print("  A-records:", text.count("\nA") + text.startswith("A"))
        print("  B-records:", len(re.findall(r"(?m)^B", text)))
        print("  G-record :", "yes" if re.search(r"(?m)^G", text) else "NO")
        return 0

    print("\nno closed IGC on the card (directory size 0) -- the firmware "
          "has not finalised a flight.\nScraping raw B-records from the "
          "image clusters as a fallback...")
    recs = scrape_brecords(a.image)
    if not recs:
        print("no B-records found either.")
        return 1
    dst = os.path.join(a.out, "scraped.igc")
    with open(dst, "w") as f:
        f.write("AXSX000SCRAPED\n")
        for r in recs:
            f.write(r + "\n")
    print("wrote %d scraped B-records to %s" % (len(recs), dst))
    print("  first:", recs[0])
    print("  last :", recs[-1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
