#!/bin/bash
# Run the Skytraxx 2.0 firmware in QEMU and show the display in a VNC viewer.
#   skytraxx/run.sh [firmware.skt] [extra qemu args...]
#
# Without an argument V1.94.skt is used and downloaded from skytraxx.eu if
# it is missing. Firmware, SD image and log live in this directory.
#
# Environment: QEMU (default: ../build/qemu-system-avr32),
# VNCVIEWER (default: vncviewer), VNC_DISPLAY (default: 5, i.e.
# 127.0.0.1:5905). Closing the viewer stops QEMU.
#
# Keys (in the viewer window):
#   Enter/Space = OK, Up/Left = up, Down/Right = down, Esc/Backspace = back,
#   P = power key (PB7). OK is held for 6 s after reset to switch the device
#   on (change with: run.sh -M skytraxx2,power-hold-ms=N).
# QEMU monitor: socat - UNIX-CONNECT:skytraxx/monitor.sock
# Log: skytraxx/qemu.log
#
# SD card: skytraxx/sdcard.img. If missing it is created as a 4 GiB sparse
# FAT32 image (the firmware needs an SDHC card, i.e. > 2 GiB) with the
# folders the firmware expects, then filled from skytraxx/sdcard/ if that
# folder exists. Delete the image to rebuild it.
# Inspect it with: mdir -/ -i skytraxx/sdcard.img ::
set -e
DIR=$(cd "$(dirname "$0")" && pwd)
cd "$DIR"

QEMU=${QEMU:-../build/qemu-system-avr32}
FW=V1.94.skt
FW_URL=https://www.skytraxx.eu/skytraxx20/V1.94.skt
SD=sdcard.img
VNCVIEWER=${VNCVIEWER:-vncviewer}
VNC_DISPLAY=${VNC_DISPLAY:-5}
VNC_PORT=$((5900 + VNC_DISPLAY))

case "$1" in *.skt|*.bin) FW=$1; shift;; esac

if [ ! -x "$QEMU" ]; then
    echo "QEMU not found at $QEMU; build it first:" >&2
    echo "  mkdir build && cd build && ../configure --target-list=avr32-softmmu && make" >&2
    exit 1
fi
for tool in mkfs.fat mmd mcopy; do
    if ! command -v $tool >/dev/null 2>&1 && [ ! -x /sbin/$tool ]; then
        echo "$tool not found (install dosfstools and mtools)" >&2
        exit 1
    fi
done
MKFS=$(command -v mkfs.fat || echo /sbin/mkfs.fat)
if ! command -v "$VNCVIEWER" >/dev/null 2>&1; then
    echo "VNC viewer '$VNCVIEWER' not found (set VNCVIEWER=...)" >&2
    exit 1
fi

# Fetch the official firmware if it is not there yet
if [ ! -f "$FW" ]; then
    if [ "$FW" != V1.94.skt ]; then
        echo "firmware $FW not found" >&2
        exit 1
    fi
    echo "downloading $FW_URL"
    if command -v curl >/dev/null 2>&1; then
        curl -fL -o "$FW.tmp" "$FW_URL"
    else
        wget -O "$FW.tmp" "$FW_URL"
    fi
    if [ "$(head -c 5 "$FW.tmp")" != AVR32 ]; then
        echo "downloaded file is not a Skytraxx firmware (.skt)" >&2
        rm -f "$FW.tmp"
        exit 1
    fi
    mv "$FW.tmp" "$FW"
fi

# folders the firmware expects on the card
SD_DIRS="SETUP FACTORY FLIGHTS AIRSPACES WAYPOINTS TASKS SOUNDS FIRMWARE MEDIA
         SYSTEM TEMP FANET COMPETITION ELEVATION"

if [ ! -f "$SD" ]; then
    rm -f "$SD.tmp"
    "$MKFS" -F 32 -n SKYTRAXX -C "$SD.tmp" $((4*1024*1024)) >/dev/null
    for d in $SD_DIRS; do
        mmd -i "$SD.tmp" "::/$d"
    done
    # files the firmware fails without; replace them with real ones from
    # your device's card by putting those into skytraxx/sdcard/
    for f in SETUP/Deutsch.txt FLIGHTS/temp.log; do
        mcopy -i "$SD.tmp" /dev/null "::/$f"
    done
    if [ -d sdcard ]; then
        ( cd sdcard && find . -type d ! -name . | sed 's|^\./||' |
          while read -r d; do mmd -D s -i "$DIR/$SD.tmp" "::/$d" 2>/dev/null || true; done
          find . -type f ! -name .keep | sed 's|^\./||' |
          while read -r f; do mcopy -o -i "$DIR/$SD.tmp" "$f" "::/$f"; done )
    fi
    mv "$SD.tmp" "$SD"
    echo "created $SD"
fi

"$QEMU" \
    -M skytraxx2 \
    -bios "$FW" \
    -drive if=sd,format=raw,file="$SD" \
    -serial null \
    -display none -vnc 127.0.0.1:"$VNC_DISPLAY" \
    -monitor unix:monitor.sock,server,nowait \
    -d guest_errors -D qemu.log \
    "$@" &
QEMU_PID=$!
trap 'kill $QEMU_PID 2>/dev/null; wait $QEMU_PID 2>/dev/null' EXIT INT TERM

# wait until QEMU listens on the VNC port (up to 10 s)
i=0
until (echo > /dev/tcp/127.0.0.1/$VNC_PORT) 2>/dev/null; do
    kill -0 $QEMU_PID 2>/dev/null || { echo "QEMU exited" >&2; exit 1; }
    i=$((i + 1)); [ $i -gt 100 ] && { echo "no VNC server on $VNC_PORT" >&2; exit 1; }
    sleep 0.1
done

"$VNCVIEWER" 127.0.0.1:"$VNC_DISPLAY"
