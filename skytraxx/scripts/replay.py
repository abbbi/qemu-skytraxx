#!/usr/bin/env python3
"""Replay a real IGC file into the emulated Skytraxx so it re-records it.

Parses the B-records of an existing IGC (position, pressure altitude, GPS
altitude, time), derives ground speed and track, and feeds the emulated
GPS (NMEA on a serial socket) and pressure sensor (baro alt-m via the QEMU
monitor) along the real flight.  Because it is a genuine flight with a
take-off and a landing, the firmware detects the flight and writes its own
signed IGC to FLIGHTS/ on the SD card.

Usage:
  replay.py <flight.igc> --gps <gps.sock> --monitor <mon.sock>
            [--boot-wait s] [--speedup f] [--stride n]
  replay.py <flight.igc> --print-center   # SKY_BARO_CENTER for a clean start
"""
import argparse
import datetime
import math
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nmea import fix_sentences

# same calibration as hw/avr32/skytraxx_baro.c
BARO_CODE_REF = 0x800000
BARO_HPA_REF = 661.11
BARO_COUNTS_PER_HPA = 0x100000 / 69.57


def hpa_for_alt(m):
    return 1013.25 * pow(1.0 - m / 44330.0, 5.25588)


def code_for_alt(m):
    c = BARO_CODE_REF + (hpa_for_alt(m) - BARO_HPA_REF) * BARO_COUNTS_PER_HPA
    return max(0, min(0xFFFFFF, round(c)))


def parse_igc(path):
    date = datetime.date.today()
    recs = []
    for line in open(path, "r", errors="replace"):
        line = line.rstrip("\n\r")
        if line.startswith("HFDTE"):
            digits = "".join(c for c in line if c.isdigit())
            # HFDTE[DATE:]DDMMYY -> take the last 6 digits
            if len(digits) >= 6:
                dd, mm, yy = (int(digits[-6:-4]), int(digits[-4:-2]),
                             int(digits[-2:]))
                date = datetime.date(2000 + yy, mm, dd)
        elif line.startswith("B") and len(line) >= 35:
            try:
                hh, mi, ss = (int(line[1:3]), int(line[3:5]), int(line[5:7]))
                lat = (int(line[7:9]) + int(line[9:14]) / 60000.0) * \
                    (1 if line[14] == "N" else -1)
                lon = (int(line[15:18]) + int(line[18:23]) / 60000.0) * \
                    (1 if line[23] == "E" else -1)
                palt = int(line[25:30])
                galt = int(line[30:35])
            except ValueError:
                continue
            t = datetime.datetime.combine(
                date, datetime.time(hh, mi, ss),
                tzinfo=datetime.timezone.utc)
            recs.append((t, lat, lon, palt, galt))
    return recs


def haversine(lat1, lon1, lat2, lon2):
    r = 6371000.0
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp = math.radians(lat2 - lat1)
    dl = math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * r * math.asin(math.sqrt(a))


def bearing(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dl = math.radians(lon2 - lon1)
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    return (math.degrees(math.atan2(y, x)) + 360) % 360


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("igc")
    ap.add_argument("--gps")
    ap.add_argument("--monitor")
    ap.add_argument("--boot-wait", type=float, default=16.0)
    ap.add_argument("--speedup", type=float, default=1.0,
                    help="wall seconds per flight second (1=real time)")
    ap.add_argument("--stride", type=int, default=1,
                    help="use every Nth record (shortens the replay)")
    ap.add_argument("--skip", type=int, default=0,
                    help="skip this many leading records (start mid-flight)")
    ap.add_argument("--limit", type=int, default=0,
                    help="replay at most this many records (0 = all)")
    ap.add_argument("--land-hold", type=float, default=60.0,
                    help="flight-seconds to stay stationary after the last "
                         "record so the firmware detects the landing and "
                         "closes + signs the IGC")
    ap.add_argument("--shotdir",
                    help="write periodic screendumps (name.NNN.ppm) here "
                         "via the same monitor, for reliable captures")
    ap.add_argument("--print-center", action="store_true")
    a = ap.parse_args()

    recs = parse_igc(a.igc)
    if not recs:
        sys.exit("no B-records found in " + a.igc)

    recs = recs[::a.stride]
    if a.skip:
        recs = recs[a.skip:]
    if a.limit:
        recs = recs[:a.limit]
    if not recs:
        sys.exit("no records left after skip/limit")

    if a.print_center:
        print(code_for_alt(recs[0][3]))
        return
    print("replaying %d records, %s -> %s" %
          (len(recs), recs[0][0].strftime("%H:%M:%S"),
           recs[-1][0].strftime("%H:%M:%S")), flush=True)

    gps = socket.socket(socket.AF_UNIX)
    gps.connect(a.gps)
    mon = socket.socket(socket.AF_UNIX)
    mon.connect(a.monitor)
    time.sleep(0.3)
    mon.setblocking(False)

    def drain():
        try:
            while mon.recv(65536):
                pass
        except (BlockingIOError, OSError):
            pass

    def set_alt(m):
        mon.sendall(("qom-set /machine/baro alt-m %.2f\n" % m).encode())
        drain()

    shot_n = [0]

    def shot():
        if not a.shotdir:
            return
        path = os.path.join(a.shotdir, "r%03d.ppm" % shot_n[0])
        mon.sendall(("screendump %s\n" % path).encode())
        drain()
        shot_n[0] += 1

    drain()
    set_alt(recs[0][3])
    print("waiting %.0fs for boot..." % a.boot_wait, flush=True)
    time.sleep(a.boot_wait)

    sats = 11
    for i, (t, lat, lon, palt, galt) in enumerate(recs):
        if i > 0:
            pt, plat, plon = recs[i - 1][0], recs[i - 1][1], recs[i - 1][2]
            dt = max(1.0, (t - pt).total_seconds())
            dist = haversine(plat, plon, lat, lon)
            speed_kn = (dist / dt) / (1852.0 / 3600.0)
            track = bearing(plat, plon, lat, lon)
        else:
            speed_kn, track = 0.0, 0.0

        for sent in fix_sentences(lat, lon, galt, speed_kn, track, sats, when=t):
            gps.sendall(sent.encode())
        if i % 30 == 0:
            shot()

        # smooth the pressure towards this record over the second
        steps = 10
        if i + 1 < len(recs):
            nxt = recs[i + 1][3]
        else:
            nxt = palt
        for k in range(steps):
            set_alt(palt + (nxt - palt) * k / steps)
            time.sleep(a.speedup / steps)

    # stay on the ground at the final fix so the firmware detects the
    # landing (speed 0, vario 0) and finalises the recording
    # The firmware's clock and its landing detector run in REAL time (it sets
    # its RTC once from GPS, then free-runs), so this phase holds still for
    # a number of REAL wall-clock seconds, independent of --speedup.
    lt, llat, llon, lpalt, lgalt = recs[-1]
    hold_secs = int(a.land_hold)
    print("landing: %ds (real) stationary at %dm..." % (hold_secs, lpalt),
          flush=True)
    for k in range(hold_secs):
        lt = lt + datetime.timedelta(seconds=1)
        for ss in fix_sentences(llat, llon, lgalt, 0.0, 0.0, sats, when=lt):
            gps.sendall(ss.encode())
        for j in range(5):
            set_alt(lpalt)
            time.sleep(0.2)
        if k % 20 == 0:
            shot()
    shot()
    print("replay finished.", flush=True)


if __name__ == "__main__":
    main()
