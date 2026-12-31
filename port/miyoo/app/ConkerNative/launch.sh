#!/bin/sh
# Conker's Bad Fur Day, native port: /mnt/SDCARD/App/ConkerNative/launch.sh (Onion / RedOnion).
# The ROM is your own US copy: in Roms/N64 on the card, or in this folder (the program finds it and checks
# its SHA-1). The save is /mnt/SDCARD/Conker/conker.eep. In this folder: conker.log (the program's log), launch.log
# (this script's) and audio.log (the sound helper's). Each session's pad states are recorded in
# /mnt/SDCARD/Conker/session.txt (the one before in session-prev.txt) with the save it started from
# (session-start.eep), so a session can be replayed headless on the Mac. MENU pressed and released alone opens the
# in-game menu (RESUME, EXIT GAME: the save is written first, then the program ends).
# The CPU clock: the program sets it while it runs and puts the governor, min/max and the
# clock back as it found them at every exit. Without a file "cpu-mhz" in this folder the clock follows the frames
# ("auto": 800 MHz in light scenes, up to a cap in heavy ones. The cap is 1800 on a Mini Plus, the clock the miyoo64
# games hold all the time there; measured on battery: 29.2 fps at 466 mA against 27.6 fps at 456 mA for a fixed 1200 MHz
# and 29.3 fps at 480 mA for a fixed 1800. On a regular Mini, and on anything not recognised as a Plus, the cap is
# 1500. The model is the number Onion writes to /tmp/deviceModel at boot: 354 a Mini Plus, 283 a Mini, 285 a Mini
# Flip; launch.log names the model and the cap). The file sets it otherwise: one number in MHz for a fixed clock (1200 is the stock
# maximum, through cpufreq; 0 leaves the clock alone), or "auto" with another cap ("auto 1400"). Above 1200 (up to
# 1800) the program writes the CPU's PLL as Onion's cpuclock does. After the program this script runs "./conker --clock-restore", which
# puts the clock back from /tmp/conker-clock.saved if a killed program could not (otherwise it does nothing).
# Sound: the program is linked statically, so libpadsp.so (the audioserver's OSS
# /dev/dsp, loaded with LD_PRELOAD) cannot reach it. When an audioserver runs, the small helper conker-audio is
# started with libpadsp preloaded on a FIFO in /tmp, and the program writes its sound into the FIFO. With no
# audioserver the program opens /dev/dsp itself. The file "audio-direct" in this folder (off by default) stops the
# audioserver for the session instead, lets the program open /dev/dsp itself, and starts the audioserver again after.
# The audioserver reads one FIFO that all its clients write into, so a client that keeps writing while the game runs
# (Onion's menu does, when it runs alongside) chops the game's sound: launch.log lists the other clients. The file
# "tone-test" in this folder (one launch, then removed) plays the helper's 6 s test tone through the FIFO, as the
# game sends its sound, instead of starting the game (its log tone.log).
DIR=$(cd "$(dirname "$0")" && pwd)
cd "$DIR" || exit 1
DATA=/mnt/SDCARD/Conker
mkdir -p "$DATA"
CPU=/sys/devices/system/cpu/cpu0/cpufreq
echo "$(date) launch; governor $(cat $CPU/scaling_governor 2>/dev/null), min $(cat $CPU/scaling_min_freq 2>/dev/null), max $(cat $CPU/scaling_max_freq 2>/dev/null), clock $(cat $CPU/scaling_cur_freq 2>/dev/null)" > launch.log
echo "started as $0 $* (LD_PRELOAD=${LD_PRELOAD:-})" >> launch.log
[ -f "$DATA/session.txt" ] && mv -f "$DATA/session.txt" "$DATA/session-prev.txt"
rm -f "$DATA/session-start.eep"
[ -f "$DATA/conker.eep" ] && cp -f "$DATA/conker.eep" "$DATA/session-start.eep"
export PORT_PLAY=1
export PORT_LOG="$DIR/conker.log"
export PORT_SAVE="$DATA/conker.eep"
export PORT_RECORD="$DATA/session.txt"
chmod +x ./conker ./conker-audio 2>/dev/null

# From the miyoo64 port kit's launcher: HOME in this folder (anything written to ~ stays
# here); the second core online if the OS left it off (the renderer's worker is pinned to it); the cores and the
# screen as found, logged. The CPU clock: the file cpu-mhz (above).
export HOME="$DIR"
MHZ=$(tr -cd '0-9' < "$DIR/cpu-mhz" 2>/dev/null)
CAP=
# the clock follows the frames: the default, or "auto" / "auto <cap>" in the file
if [ ! -f "$DIR/cpu-mhz" ]; then MHZ=auto
elif grep -qi '^ *auto' "$DIR/cpu-mhz" 2>/dev/null; then CAP=$MHZ; MHZ=auto
fi
# The model, as Onion tells it: its runtime.sh writes /tmp/deviceModel at boot (285 when the Mini Flip's lid sensor
# is there, else 354 when the Plus's AXP power chip answers, else 283). PORT_MODEL stands in for the file (a test of
# the other model's branch; the program reads it too). The default cap: 1800 on a Mini Plus, 1500 on a Mini and on
# anything not recognised as a Plus (the program sets the clock only on a Mini or a Mini Plus).
MODEL=${PORT_MODEL:-}
[ -z "$MODEL" ] && [ -f /tmp/deviceModel ] && MODEL=$(tr -cd '0-9' < /tmp/deviceModel)
case "$MODEL" in
    354) MODEL_NAME="Mini Plus"; DEFCAP=1800 ;;
    283) MODEL_NAME="Mini"; DEFCAP=1500 ;;
    285) MODEL_NAME="Mini Flip"; DEFCAP=1500 ;;
    *) MODEL_NAME="not recognised"; DEFCAP=1500 ;;
esac
echo "model: ${MODEL:-none} ($MODEL_NAME${PORT_MODEL:+, forced by PORT_MODEL}); the scene clock's default cap $DEFCAP MHz" >> launch.log
CAPNOTE=
if [ "$MHZ" = auto ]; then
    export PORT_CPU_MAX="${CAP:-$DEFCAP}"
    if [ -n "$CAP" ]; then CAPNOTE=" (cap $CAP, from the file cpu-mhz)"; else CAPNOTE=" (cap $DEFCAP, the default for this model)"; fi
fi
if [ -n "$MHZ" ]; then export PORT_CPU_MHZ="$MHZ"; echo "clock: cpu-mhz $MHZ$CAPNOTE" >> launch.log; fi
CPU1=/sys/devices/system/cpu/cpu1/online
[ -f "$CPU1" ] && [ "$(cat "$CPU1" 2>/dev/null)" = 0 ] && { echo 1 > "$CPU1"; } 2>/dev/null
echo "cores online: $(cat /sys/devices/system/cpu/online 2>/dev/null); fb0 $(cat /sys/class/graphics/fb0/virtual_size 2>/dev/null)" >> launch.log

# Sound.
unset LD_PRELOAD PORT_DSP
FIFO=/tmp/conker-audio.fifo
HELPER=
AS_CMD=
rm -f "$FIFO" "$FIFO.state"
AS_PID=$(pgrep audioserver 2>/dev/null | head -n 1)
if [ -n "$AS_PID" ] && [ -f "$DIR/audio-direct" ]; then
    # the switch: no audioserver for the session; its command line is kept to start it again after the game
    AS_CMD=$(tr '\0' ' ' < /proc/$AS_PID/cmdline 2>/dev/null)
    AS_DIR=$(readlink /proc/$AS_PID/cwd 2>/dev/null)
    STOP=/mnt/SDCARD/.tmp_update/script/stop_audioserver.sh
    if [ -x "$STOP" ]; then "$STOP" > /dev/null 2>&1; else kill "$AS_PID" 2>/dev/null; fi
    sleep 1
    echo "sound: audio-direct: audioserver stopped ($AS_CMD), the program opens /dev/dsp itself" >> launch.log
elif [ -n "$AS_PID" ]; then
    PADSP=
    for P in /mnt/SDCARD/miyoo/lib/libpadsp.so /customer/lib/libpadsp.so; do
        if [ -f "$P" ]; then PADSP=$P; break; fi
    done
    if [ -z "$PADSP" ]; then
        echo "sound: an audioserver runs but no libpadsp.so was found: silent" >> launch.log
        export PORT_DSP=none
    elif [ ! -x ./conker-audio ]; then
        echo "sound: no conker-audio in this folder: silent" >> launch.log
        export PORT_DSP=none
    elif mkfifo "$FIFO"; then
        # the helper's options, if a file "audio-options" in this folder gives any (e.g. "--cushion 40")
        AUDIO_OPTS=$(cat "$DIR/audio-options" 2>/dev/null)
        LD_PRELOAD="$PADSP" ./conker-audio $AUDIO_OPTS "$FIFO" > audio.log 2>&1 &
        HELPER=$!
        export PORT_DSP="$FIFO"
        echo "sound: conker-audio (pid $HELPER) with $PADSP, through $FIFO" >> launch.log
    else
        echo "sound: cannot make $FIFO: silent" >> launch.log
        export PORT_DSP=none
    fi
else
    echo "sound: no audioserver: the program opens /dev/dsp itself" >> launch.log
fi
if [ -n "$AS_PID" ]; then # the audioserver's other clients: their writes would interleave with ours
    OTHERS=
    for P in /proc/[0-9]*; do
        [ "${P#/proc/}" = "$AS_PID" ] && continue
        ls -l "$P/fd" 2>/dev/null | grep -q audio_fifo_server && OTHERS="$OTHERS $(cat "$P/comm" 2>/dev/null)(${P#/proc/})"
    done
    echo "sound: other audioserver clients:${OTHERS:- none}" >> launch.log
fi

if [ -f "$DIR/tone-test" ] && [ -n "$HELPER" ]; then
    # the helper's test tone instead of the game, exactly through the game's path (header, FIFO, the helper's count)
    rm -f "$DIR/tone-test"
    echo "tone-test: 6 s of 440 Hz (both sides, left, right) through $FIFO instead of the game" >> launch.log
    ./conker-audio --dsp "$FIFO" --tone 440 --seconds 6 > tone.log 2>&1
    RC=$?
else

# RAOfflineProxy (another app's background service, about 43% of a core all the time) is paused while the game runs
# and resumed after it in every case, a crash included; nothing else about it is changed.
PROXY=$(pgrep -f "[/]App/RAOfflineProxy/" | tr '\n' ' ')
[ -n "$PROXY" ] && kill -STOP $PROXY 2>/dev/null && echo "RAOfflineProxy paused ($PROXY)" >> launch.log
# 0: run until the game stops. A signal from the OS is passed on: the game saves and exits.
./conker 0 &
PID=$!
trap 'kill -TERM $PID 2>/dev/null' TERM INT HUP
wait $PID
RC=$?
while kill -0 $PID 2>/dev/null; do wait $PID; RC=$?; done # a signal ended the wait early
fi
# The clock as found, if the program could not put it back itself (killed): its saved state is still in /tmp.
[ -f /tmp/conker-clock.saved ] && ./conker --clock-restore >> launch.log 2>&1
[ -n "${PROXY:-}" ] && kill -CONT $PROXY 2>/dev/null && echo "RAOfflineProxy resumed ($PROXY)" >> launch.log

# The helper ends when the program closes the FIFO; it is stopped if it has not after 2 s.
if [ -n "$HELPER" ]; then
    for i in 1 2; do kill -0 "$HELPER" 2>/dev/null || break; sleep 1; done
    kill "$HELPER" 2>/dev/null
    wait "$HELPER" 2>/dev/null
fi
rm -f "$FIFO" "$FIFO.state"
if [ -n "$AS_CMD" ] && ! pgrep audioserver > /dev/null 2>&1; then
    START=/mnt/SDCARD/.tmp_update/script/start_audioserver.sh
    if [ -x "$START" ]; then "$START" > /dev/null 2>&1 &
    else (cd "${AS_DIR:-/}" && exec $AS_CMD) > /dev/null 2>&1 &
    fi
    echo "sound: audioserver started again ($( [ -x "$START" ] && echo "$START" || echo "$AS_CMD"))" >> launch.log
fi
echo "$(date) ended ($RC); governor $(cat $CPU/scaling_governor 2>/dev/null), min $(cat $CPU/scaling_min_freq 2>/dev/null), max $(cat $CPU/scaling_max_freq 2>/dev/null), clock $(cat $CPU/scaling_cur_freq 2>/dev/null)" >> launch.log
sync
exit $RC
