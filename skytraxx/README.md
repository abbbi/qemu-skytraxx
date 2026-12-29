# Skytraxx 2.0 firmware in QEMU

This tree adds an AVR32 target (`qemu-system-avr32`) and a `skytraxx2`
machine that boots the original Skytraxx 2.0 variometer firmware
(`.skt` files, e.g. V1.94).

## Build

    mkdir build && cd build
    ../configure --target-list=avr32-softmmu
    make

## Run

    skytraxx/run.sh

The script

- downloads `V1.94.skt` from skytraxx.eu into this directory if it is missing
  (or pass another firmware: `skytraxx/run.sh V1.93.skt`),
- creates the SD card image `sdcard.img` with the folders the firmware
  expects, if it is missing,
- starts QEMU with the display on VNC `127.0.0.1:5905` and opens
  `vncviewer`; closing the viewer stops QEMU.

Needs `dosfstools`, `mtools`, `curl` (or `wget`) and a VNC viewer.
Extra arguments are passed on to QEMU.

### Keys

| Key                 | Button          |
|---------------------|-----------------|
| Enter / Space       | OK (power on)   |
| Up / Left           | Up              |
| Down / Right        | Down            |
| Esc / Backspace     | Back            |
| P                   | Power key (PB7) |

After reset the machine presses OK for 6 s, like switching the device on
by hand; after the countdown the flight screen appears. Change the time
with `skytraxx/run.sh -M skytraxx2,power-hold-ms=N` (0 = don't press; the
firmware then switches off again with "Shut down N").

### SD card

`sdcard.img` is a 4 GiB sparse FAT32 file (the firmware only accepts SDHC
cards, i.e. larger than 2 GiB). It gets empty placeholders for
`SETUP/Deutsch.txt` and `FLIGHTS/temp.log`, without which the firmware stops
with "File not found!".

To use the contents of a real card, copy them to `skytraxx/sdcard/`, delete
`sdcard.img` and start `run.sh` again; files in `sdcard/` replace the
placeholders. Inspect the image with `mdir -/ -i skytraxx/sdcard.img ::`.

### Other

- QEMU monitor: `socat - UNIX-CONNECT:skytraxx/monitor.sock`
- Guest errors are logged to `skytraxx/qemu.log`
- Environment: `QEMU`, `VNCVIEWER`, `VNC_DISPLAY`

## Sensor simulation (flights)

The pressure sensor and GPS are emulated, so the firmware shows real
altitude, vario, clock, satellites, speed and heading, and can be driven
through a flight. Two headless modes feed the sensors and then try to pull
the recording off the card:

    skytraxx/run.sh simulate                 # a synthetic flight
    skytraxx/run.sh replay <flight.igc>      # replay a real IGC file

Both make a sparse writable copy `skytraxx/flight.img` of `sdcard.img`,
start QEMU with no display, open two unix sockets (`gps.sock` for NMEA,
`monitor.sock` for the QEMU monitor), run the feeder script, and finally
run `scripts/igc_extract.py`. `GROUND_ALT=<m>` sets the take-off altitude
for `simulate` (default 400).

### How it works

- **Pressure sensor** – `hw/avr32/skytraxx_baro.c` models the AD7799 ADC on
  SPI0/NPCS0. The QOM object `/machine/baro` has a runtime property `alt-m`
  (pressure altitude in metres, settable through the monitor with
  `qom-set /machine/baro alt-m <m>`); a 20 ms slew turns the 1 Hz set points
  into a smooth signal so the firmware's vario does not spike.
  `SKY_BARO_CENTER` (raw ADC code) sets the power-on altitude.
- **GPS** – standard NMEA (GGA/GSA/GSV/RMC) at 9600 baud on USART0, written
  to `gps.sock`. The firmware takes its clock, satellite count, speed,
  heading and position from it.

### Scripts (`skytraxx/scripts/`)

| File             | Purpose                                                  |
|------------------|----------------------------------------------------------|
| `nmea.py`        | build GGA/GSA/GSV/RMC sentences with correct checksums   |
| `gpsfeed.py`     | feed a stationary GPS fix to a socket                     |
| `sim.py`         | fly a synthetic profile (GPS + `alt-m`)                   |
| `replay.py`      | replay the values of a real IGC (`--print-center`, `--skip`, `--limit`, `--speedup`, `--land-hold`) |
| `igc_extract.py` | copy the newest IGC off the card; fall back to scraping raw B-records |

### Speeding up a replay

The GPS link is a real 9600-baud UART, which caps the feed at roughly one
fix per second — feeding faster overruns the receiver and the NMEA parser
desyncs. The firmware also keeps its own clock in real time (it sets it once
from GPS and then free-runs), so a faithful replay runs in real time; a full
10-minute flight takes 10 minutes. Raising the CPU clock does not help,
because the bottleneck is the serial link and the real-time clock, not CPU
speed.

## What is emulated

AT32UC3A0512: AVR32 UC3 core, interrupt controller, power manager (clocks),
flash controller with user page, GPIO, timer/counter, ADC, USARTs and SPI.
On the board: the RA8806 240x160 LCD (bit-banged on port B), the keys on
port A, a fixed battery voltage, an SPI SD card on SPI1, the AD7799 pressure
sensor on SPI0, and GPS NMEA on USART0. Other peripherals (USB, TWI, audio
ABDAC, PWM, PDCA DMA, RTC, ...) are register stubs.

## Known issues

- **Flight recording hangs after the first IGC sector (open).** The firmware
  starts recording (it writes real IGC B-records — position, pressure and GPS
  altitude — into the file's data clusters), but after the first 512-byte
  data block is flushed, i.e. after exactly ~13 B-records (~12 s of flight),
  it hangs. The clock, GPS and altitude freeze while the display keeps
  redrawing, and the IGC is never closed, so its directory entry stays 0 bytes
  and no header or G-record (signature) is written. Reproducible and
  data-independent — both `simulate` and `replay` hang at the same point.

  What was ruled out: it is not the GPS baud rate (a stationary feed runs for
  minutes), not the stubbed PDCA/ABDAC/PWM/RTC (none are touched during the
  flight), and not SD write-busy (the `ssi-sd` model signals "ready"
  correctly). The CPU spins in a tight loop at guest PC `0x80035854`, inside a
  decimal-to-ASCII digit/carry formatting routine (function at `0x80035834`):
  an index register runs off into negative values and the loop never reaches
  its end condition. This is triggered by the first-sector-flush / recording
  path. `scripts/igc_extract.py` therefore falls back to scraping the raw
  B-records that are already on the card.

  Next steps for debugging: disassemble the AVR32 function at `0x80035834`
  with proper tooling (e.g. Ghidra's AVR32 processor module or the Atmel
  avr32 binutils) to find the loop's exact termination condition and what
  value makes the index go negative; find its caller (a relative `rcall` from
  nearby) to learn which value/buffer it formats at the flush; and check what
  the firmware reads back from the SPI SD controller (`hw/avr32/uc3a_spi.c`)
  during the 512-byte write burst.

- Text from the two display layers can overlap; the layer combination of
  the RA8806 is not modelled exactly.
