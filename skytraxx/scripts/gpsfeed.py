#!/usr/bin/env python3
"""Feed NMEA into the Skytraxx GPS UART (QEMU serial socket).

Streams a stationary fix once per second. For a moving flight that the
firmware records, use sim.py instead.

Usage: gpsfeed.py <unix-socket> [--lat L] [--lon L] [--alt m] [--sats n]
"""
import argparse
import math
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nmea import fix_sentences


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sock")
    ap.add_argument("--lat", type=float, default=47.9876)
    ap.add_argument("--lon", type=float, default=7.8712)
    ap.add_argument("--alt", type=float, default=240.0)
    ap.add_argument("--speed", type=float, default=0.0)   # knots
    ap.add_argument("--track", type=float, default=0.0)
    ap.add_argument("--sats", type=int, default=9)
    a = ap.parse_args()

    s = socket.socket(socket.AF_UNIX)
    s.connect(a.sock)
    lat, lon = a.lat, a.lon
    while True:
        for sent in fix_sentences(lat, lon, a.alt, a.speed, a.track, a.sats):
            s.sendall(sent.encode())
        if a.speed:
            d = a.speed * 1852.0 / 3600.0
            lat += d * math.cos(math.radians(a.track)) / 111320.0
            lon += d * math.sin(math.radians(a.track)) / \
                (111320.0 * math.cos(math.radians(lat)))
        time.sleep(1.0)


if __name__ == "__main__":
    main()
