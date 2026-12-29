#!/usr/bin/env python3
"""Fly a simulated flight so the firmware records (and signs) an IGC file.

Drives the emulated GPS (NMEA on a serial socket) and the pressure sensor
(baro alt-m via the QEMU monitor) together along a short flight profile:
ground wait, take-off and climb, a glide, then landing. The firmware starts
recording when it sees the climb and forward motion, and writes the IGC to
FLIGHTS/ on the SD card when the flight ends.

Usage:
  sim.py --gps <gps.sock> --monitor <mon.sock> [--ground-alt m]
         [--lat L] [--lon L] [--boot-wait s] [--speedup N]
"""
import argparse
import math
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nmea import fix_sentences

KN = 1852.0 / 3600.0   # knots -> m/s

# (seconds, ground-speed kn, climb m/s, track deg)
PROFILE = [
    ("ground",  8,  0.0,  0.0,   0),
    ("climb",  50, 18.0,  1.3,  45),
    ("glide",  30, 22.0, -0.7,  90),
    ("climb2", 30, 16.0,  0.9, 160),
    ("sink",   12, 10.0, -1.5, 160),
    ("land",   25,  0.0,  0.0, 160),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gps", required=True)
    ap.add_argument("--monitor", required=True)
    ap.add_argument("--lat", type=float, default=47.9876)
    ap.add_argument("--lon", type=float, default=7.8712)
    ap.add_argument("--ground-alt", type=float, default=400.0)
    ap.add_argument("--sats", type=int, default=11)
    ap.add_argument("--boot-wait", type=float, default=10.0)
    ap.add_argument("--speedup", type=float, default=1.0,
                    help="wall-clock seconds per flight second (<1 = faster)")
    ap.add_argument("--scale", type=float, default=1.0,
                    help="scale every flight phase duration (e.g. 0.4 = short)")
    ap.add_argument("--land-hold", type=int, default=40,
                    help="seconds stationary after landing (lets the firmware "
                         "detect the landing and close + sign the IGC)")
    a = ap.parse_args()

    gps = socket.socket(socket.AF_UNIX)
    gps.connect(a.gps)
    mon = socket.socket(socket.AF_UNIX)
    mon.connect(a.monitor)
    time.sleep(0.3)
    mon.setblocking(False)

    def drain():
        # the HMP monitor echoes every command; if we never read it, QEMU's
        # output buffer fills and command processing stalls (freezing qom-set)
        try:
            while mon.recv(65536):
                pass
        except (BlockingIOError, OSError):
            pass

    drain()

    def set_alt(metres):
        mon.sendall(("qom-set /machine/baro alt-m %.2f\n" % metres).encode())
        drain()

    print("waiting %.0fs for boot..." % a.boot_wait, flush=True)
    time.sleep(a.boot_wait)

    lat, lon = a.lat, a.lon
    alt = a.ground_alt
    set_alt(alt)
    # Update the pressure at ~20 Hz (interpolated) and the GPS at 1 Hz.  The
    # firmware samples the barometer fast, so a once-a-second pressure step
    # looks like a huge vario spike; fine sub-steps keep the vario smooth,
    # which is what the firmware's take-off detection needs.
    sub = 10
    dt = 1.0 / sub
    t = 0.0

    def tick(speed, climb, track, sec):
        nonlocal lat, lon, alt, t
        for i in range(sec * sub):
            if i % sub == 0:   # one NMEA fix per second
                for s in fix_sentences(lat, lon, alt, speed, track, a.sats):
                    gps.sendall(s.encode())
            wobble = 0.3 * math.sin(t * 0.6) if climb > 0 else 0.0
            set_alt(alt + wobble)
            dist = speed * KN * dt
            lat += dist * math.cos(math.radians(track)) / 111320.0
            lon += dist * math.sin(math.radians(track)) / \
                (111320.0 * math.cos(math.radians(lat)))
            alt += climb * dt
            t += dt
            time.sleep(dt * a.speedup)

    print("flying...", flush=True)
    last_track = 0
    for name, dur, speed, climb, track in PROFILE:
        tick(speed, climb, track, max(1, round(dur * a.scale)))
        last_track = track
        print("  phase %-7s t=%.0fs  alt=%.0fm" % (name, t, alt), flush=True)

    # stationary at the final altitude so the firmware detects the landing
    # (speed 0, vario 0) and closes + signs the IGC file
    tick(0.0, 0.0, last_track, a.land_hold)
    print("landed.", flush=True)


if __name__ == "__main__":
    main()
