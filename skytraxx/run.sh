#!/bin/bash
# Run the Skytraxx 2.0 firmware in QEMU.
#
#   skytraxx/run.sh [firmware.skt] [extra qemu args...]
#       show the display in a VNC viewer (default).
#
#   skytraxx/run.sh simulate [sim.py options] [firmware.skt] [extra qemu args...]
#       run that feeds a synthetic flight (GPS + pressure) via
#       skytraxx/scripts/sim.py, then extracts the IGC (scripts/igc_extract.py).
#
#   skytraxx/run.sh replay <flight.igc> [replay.py options] [firmware.skt]
#                   [extra qemu args...]
#       run that replays the values of a real IGC file via
#       skytraxx/scripts/replay.py, then extracts the recording.
#
#   The script options are the "--name value" / "--name=value" arguments
#   right after the mode (or the IGC), e.g.
#       run.sh replay flight.igc --skip 300 --limit 600
#   A lone "--" ends them. See scripts/replay.py --help / sim.py --help.
#
#   simulate and replay also serve the display on VNC and open the viewer
#   if one is installed; closing it does not stop the flight. Set
#   VNCVIEWER= (empty) to only serve VNC without opening a viewer.
#
# Without an argument V1.94.skt is used and downloaded from skytraxx.eu if
# it is missing. Firmware, SD image and log live in this directory.
#
# Environment: QEMU (default: ../build/qemu-system-avr32),
# VNCVIEWER (default: vncviewer), VNC_DISPLAY (default: 5, i.e.
# 127.0.0.1:5905). In the default mode closing the viewer stops QEMU.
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
VNCVIEWER=${VNCVIEWER-vncviewer}
VNC_DISPLAY=${VNC_DISPLAY:-5}
VNC_PORT=$((5900 + VNC_DISPLAY))

MODE=
case "$1" in simulate|replay) MODE=$1; shift;; esac
REPLAY_IGC=
if [ "$MODE" = replay ]; then
    REPLAY_IGC=$1; shift
    [ -f "$REPLAY_IGC" ] || { echo "replay needs an existing .igc file" >&2; exit 1; }
fi
# options for the feeder script (replay.py / sim.py)
FEED_ARGS=()
if [ -n "$MODE" ]; then
    while [ $# -gt 0 ]; do
        case "$1" in
            --) shift; break;;
            --*=*) FEED_ARGS+=("$1"); shift;;
            --*) [ $# -ge 2 ] || { echo "option $1 needs a value" >&2; exit 1; }
                 FEED_ARGS+=("$1" "$2"); shift 2;;
            *) break;;
        esac
    done
fi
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
if [ -z "$MODE" ] && ! command -v "$VNCVIEWER" >/dev/null 2>&1; then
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

# ---------------------------------------------------------------------------
# Headless simulate / replay modes: feed the sensors, then extract the record.
# ---------------------------------------------------------------------------
if [ -n "$MODE" ]; then
    SCRIPTS="$DIR/scripts"
    FLIGHT="$DIR/flight.img"
    GROUND_ALT=${GROUND_ALT:-400}
    echo "preparing writable flight image $FLIGHT (sparse copy of $SD)"
    cp --sparse=always "$SD" "$FLIGHT"
    rm -f "$DIR/gps.sock" "$DIR/monitor.sock"

    # Start the pressure sensor at the right altitude so there is no startup
    # vario spike. SKY_BARO_CENTER is the raw AD7799 code for that altitude.
    if [ "$MODE" = replay ]; then
        CENTER=$(python3 -I "$SCRIPTS/replay.py" "$REPLAY_IGC" "${FEED_ARGS[@]}" --print-center)
    else
        CENTER=$(python3 -I -c "import sys; sys.path.insert(0, '$SCRIPTS'); import replay; print(replay.code_for_alt($GROUND_ALT))")
    fi

    SKY_BARO_AMP=0 SKY_BARO_CENTER="$CENTER" "$QEMU" \
        -M skytraxx2 \
        -bios "$FW" \
        -drive if=sd,format=raw,file="$FLIGHT" \
        -chardev socket,id=gps,path="$DIR/gps.sock",server=on,wait=off \
        -serial chardev:gps -serial null -serial null -serial null \
        -display none -vnc 127.0.0.1:"$VNC_DISPLAY" \
        -monitor unix:"$DIR/monitor.sock",server,nowait \
        -d guest_errors -D qemu.log \
        "$@" &
    QEMU_PID=$!
    VIEWER_PID=
    trap 'kill $QEMU_PID $VIEWER_PID 2>/dev/null; wait $QEMU_PID 2>/dev/null' EXIT INT TERM

    i=0
    until [ -S "$DIR/gps.sock" ] && [ -S "$DIR/monitor.sock" ]; do
        kill -0 $QEMU_PID 2>/dev/null || { echo "QEMU exited" >&2; exit 1; }
        i=$((i + 1)); [ $i -gt 100 ] && { echo "QEMU sockets did not appear" >&2; exit 1; }
        sleep 0.1
    done

    # watch the vario while it flies; the viewer is optional
    echo "display on VNC 127.0.0.1:$VNC_PORT"
    if [ -n "$VNCVIEWER" ] && command -v "$VNCVIEWER" >/dev/null 2>&1; then
        i=0
        until (echo > /dev/tcp/127.0.0.1/$VNC_PORT) 2>/dev/null; do
            i=$((i + 1)); [ $i -gt 100 ] && break
            sleep 0.1
        done
        "$VNCVIEWER" 127.0.0.1:"$VNC_DISPLAY" >/dev/null 2>&1 &
        VIEWER_PID=$!
    fi

    if [ "$MODE" = replay ]; then
        echo "replaying $REPLAY_IGC (real time -- a full flight takes as long"
        echo "as the original) ..."
        python3 -I "$SCRIPTS/replay.py" "$REPLAY_IGC" \
            --gps "$DIR/gps.sock" --monitor "$DIR/monitor.sock" "${FEED_ARGS[@]}"
    else
        echo "simulating a flight ..."
        python3 -I "$SCRIPTS/sim.py" \
            --gps "$DIR/gps.sock" --monitor "$DIR/monitor.sock" \
            --ground-alt "$GROUND_ALT" "${FEED_ARGS[@]}"
    fi

    echo
    echo "extracting the recording from $FLIGHT ..."
    python3 -I "$SCRIPTS/igc_extract.py" "$FLIGHT" --out "$DIR" || true
    exit 0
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
