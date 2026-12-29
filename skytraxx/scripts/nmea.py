"""Helpers to build NMEA 0183 sentences for the emulated GPS."""
import datetime


def checksum(body):
    c = 0
    for ch in body:
        c ^= ord(ch)
    return f"${body}*{c:02X}\r\n"


def deg(v, is_lat):
    hemi = ('N' if v >= 0 else 'S') if is_lat else ('E' if v >= 0 else 'W')
    v = abs(v)
    d = int(v)
    m = (v - d) * 60.0
    width = 2 if is_lat else 3
    return f"{d:0{width}d}{m:07.4f}", hemi


def fix_sentences(lat, lon, alt_m, speed_kn, track_deg, sats, when=None):
    """Return GGA, GSA, GSV, RMC for one position fix."""
    now = when or datetime.datetime.now(datetime.timezone.utc)
    hhmmss = now.strftime("%H%M%S")
    ddmmyy = now.strftime("%d%m%y")
    lats, lath = deg(lat, True)
    lons, lonh = deg(lon, False)
    gga = checksum(f"GPGGA,{hhmmss}.00,{lats},{lath},{lons},{lonh},"
                   f"1,{sats:02d},0.8,{alt_m:.1f},M,48.0,M,,")
    gsa = checksum("GPGSA,A,3,01,02,03,04,05,06,07,08,,,,,1.5,0.8,1.2")
    gsv = checksum(f"GPGSV,1,1,{sats:02d},01,45,090,40,02,40,120,38,"
                   "03,35,150,36,04,30,180,34")
    rmc = checksum(f"GPRMC,{hhmmss}.00,A,{lats},{lath},{lons},{lonh},"
                   f"{speed_kn:.1f},{track_deg:.1f},{ddmmyy},,,A")
    return gga, gsa, gsv, rmc
