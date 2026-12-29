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
through a flight. Two modes feed the sensors and then try to pull
the recording off the card:

    skytraxx/run.sh simulate                 # a synthetic flight
    skytraxx/run.sh replay <flight.igc>      # replay a real IGC file

Options for the feeder script go right after the mode (or the IGC file),
before an optional firmware file and extra QEMU arguments; a lone `--`
ends them:

    skytraxx/run.sh replay flight.igc --skip 300 --limit 600
    skytraxx/run.sh simulate --scale 0.4 --land-hold 60

See `scripts/replay.py --help` and `scripts/sim.py --help`.

Both record a complete, signed IGC (header, B-records, G-record) into
`FLIGHTS/<year>/<month>/<day>/` on the card. They make a sparse writable
copy `skytraxx/flight.img` of `sdcard.img`, start QEMU with two unix
sockets (`gps.sock` for NMEA, `monitor.sock` for the QEMU monitor), run
the feeder script, and finally run `scripts/igc_extract.py`, which copies
the IGC into this directory. `GROUND_ALT=<m>` sets the take-off altitude
for `simulate` (default 400).

While the flight runs, the display is served on VNC `127.0.0.1:5905` and
`vncviewer` is opened in the background if it is installed, so you can
watch the vario. Closing the viewer does not stop the flight; reconnect
any time. `VNCVIEWER=` (empty) serves VNC without opening a viewer.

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

- Text from the two display layers can overlap; the layer combination of
  the RA8806 is not modelled exactly.
