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

## What is emulated

AT32UC3A0512: AVR32 UC3 core, interrupt controller, power manager (clocks),
flash controller with user page, GPIO, timer/counter, ADC, USARTs and SPI.
On the board: the RA8806 240x160 LCD (bit-banged on port B), the keys on
port A, a fixed battery voltage, and an SPI SD card on SPI1. Other
peripherals (USB, TWI, audio, ...) are register stubs.

## Known issues

- Text from the two display layers can overlap; the layer combination of
  the RA8806 is not modelled exactly.
- No sensors (pressure, GPS), no audio, no USB: altitude, vario and speed
  stay at 0, the clock starts at 1:00:00.
