#!/bin/sh
# Speed bench on the Miyoo: the recorded session devrun1 run on the device at a
# fixed CPU clock, one table per scene (the rain outside the bar, the chair and vomit cutscenes, ...).
#   tools/miyoo/bench.sh headless [elf]      replayed headless, every frame drawn (PORT_GFX=1), depth on; deterministic:
#                                            the same frames every run. Default port/build/conker-port.elf (stripped
#                                            here). About 11 minutes on the device.
#   tools/miyoo/bench.sh play [app folder]   play mode on the screen with sound (the helper through the audioserver, as
#                                            launch.sh), devrun1 as scripted pad, real-time pacing. Default
#                                            port/build/app/ConkerNative (tools/miyoo/pack.sh). About 15 minutes.
#   tools/miyoo/bench.sh table headless|play <folder> [--windows]   the table again from a collected run
# Settings: BENCH_KHZ (default 1200000; one of the device's scaling_available_frequencies), BENCH_FRAMES (headless: the
# last frame, default 15600), BENCH_VIS (play: retraces, default 52500 = 875 s), BENCH_TAG (results in
# port/build/bench/<mode>[-<tag>]/), BENCH_COLLECT=1 (only wait for and collect a run already started),
# BENCH_ENV="A=1 B=2" (extra environment for the game on the device, e.g. PORT_ASYNC_DRAW=1; no spaces inside values).
# The device side is tools/miyoo/bench-device.sh: the clock and /tmp/stay_awake for the run only, MainUI paused in play
# mode, all put back by its trap; a 1 s sampler of cpu0/cpu1 and every thread. Files on the device:
# /mnt/SDCARD/Conker/bench5/ only (and /tmp/conker-bench*). Its own save file (never the card's).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
mode=${1:-}
if [ "$mode" = table ]; then shift; exec python3 tools/miyoo/bench_table.py "$@"; fi
case $mode in headless|play) ;; *) sed -n '2,17p' "$0"; exit 2 ;; esac
src=${2:-}
khz=${BENCH_KHZ:-1200000}
host=$(tools/miyoo/device-host.sh)
dev=/mnt/SDCARD/Conker/bench5
out=port/build/bench/$mode${BENCH_TAG:+-$BENCH_TAG}
# Each run has its own results folder on the device (mode and tag): the claim is released when the run ends, before
# this side has collected the files, and a start that removed a shared folder then lost them (twice).
dout=$dev/out-$mode${BENCH_TAG:+-$BENCH_TAG}
on() { ssh -o BatchMode=yes -o ConnectTimeout=10 "$host" "$@"; }
on true 2>/dev/null || { echo "bench: no SSH connection to the device"; exit 2; }
mkdir -p "$out"
if [ "${BENCH_COLLECT:-0}" != 1 ]; then
    # One run at a time: an atomic claim on the device (mkdir), released by bench-device.sh's trap when its run ends. A
    # claim older than 5 minutes with no game and no bench-device.sh running (a start that lost its connection) is stale.
    # The claim's stamp (date and pid) names one owner. A takeover removes the stale claim only if its stamp is still the
    # one read here and then makes a new one with mkdir (atomic), all in one command: of two starts that both found it
    # stale, only one gets it (two play runs took the same stale claim 3 s apart and drew on one screen).
    claim=/tmp/conker-bench.claim
    stamp="$(date -u +%FT%T) $$"
    if ! on "mkdir $claim 2>/dev/null && echo '$stamp' > $claim/started"; then
        old=$(on "cat $claim/started 2>/dev/null; true")
        on "pgrep -f \"[b]ench-device.sh\" >/dev/null || pgrep conker-port.elf >/dev/null || pidof conker >/dev/null ||
            [ -z \"\$(find $claim -maxdepth 0 -mmin +5)\" ]" &&
            { echo "bench: a run is going on the device (claim $claim); wait and retry"; exit 2; }
        on "[ \"\$(cat $claim/started 2>/dev/null)\" = '$old' ] && rm -rf $claim; mkdir $claim 2>/dev/null &&
            echo '$stamp' > $claim/started" ||
            { echo "bench: another start took the stale claim first; wait and retry"; exit 2; }
        echo "bench: stale claim (no run on the device): taken over"
    fi
    on "for f in $dev/out-*; do [ -d \$f ] && [ ! -f \$f/done ] && echo \$f; done; true" | grep -q . &&
        on "pgrep -f \"[b]ench-device.sh\" >/dev/null" &&
        { on "rm -rf $claim"; echo "bench: a run is still going on the device (no done file); BENCH_COLLECT=1 to collect it"; exit 2; }
    on "grep -qw $khz /sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies" ||
        { echo "bench: $khz kHz is not one of the device's clocks"; exit 2; }
    rm -f "$out"/*
    on "for f in $dev/out-*; do [ -f \$f/done ] && [ -n \"\$(find \$f -maxdepth 0 -mmin +720)\" ] && rm -rf \$f; done; true" # finished runs older than 12 h
    on "mkdir -p $dev/hl $dev/play && rm -rf $dout && mkdir -p $dout"
    if [ "$mode" = headless ]; then
        elf=${src:-port/build/conker-port.elf}
        docker run --rm --platform linux/amd64 --network none -v "$here":/src -w /src conker-miyoo-gcc \
            arm-linux-gnueabihf-strip -o port/build/bench-strip.elf "$elf"
        on "cat > $dev/hl/conker-port.elf && chmod +x $dev/hl/conker-port.elf" < port/build/bench-strip.elf
        vis=$(( ${BENCH_FRAMES:-15600} * 21 / 10 + 300 ))
    else
        app=${src:-port/build/app/ConkerNative}
        [ -f "$app/conker" ] && [ -f "$app/conker-audio" ] || { echo "bench: no conker and conker-audio in $app (tools/miyoo/pack.sh)"; exit 2; }
        on "cat > $dev/play/conker && chmod +x $dev/play/conker" < "$app/conker"
        on "cat > $dev/play/conker-audio && chmod +x $dev/play/conker-audio" < "$app/conker-audio"
        vis=${BENCH_VIS:-52500}
        # play mode takes the keys from /dev/input and overwrites a PORT_INPUT script with them: the recording goes in
        # as key events instead (its stick values are the d-pad's), each at its graphics frame
        python3 port/tools/pad_tools.py evdev tools/miyoo/replays/devrun1.txt port/build/bench-devrun1.evdev > /dev/null
        on "cat > $dev/devrun1.evdev" < port/build/bench-devrun1.evdev
    fi
    on "cat > $dev/devrun1.txt" < tools/miyoo/replays/devrun1.txt
    on "cat > $dev/bench-device.sh" < tools/miyoo/bench-device.sh
    # The ROM on the card (Roms/N64) by its SHA-1 in any byte order, as device-check.sh; never copied from here.
    hashes=$(python3 - baserom.us.z64 <<'EOF'
import hashlib, sys
b = open(sys.argv[1], 'rb').read()
v = bytearray(b); v[0::2], v[1::2] = b[1::2], b[0::2]
n = bytearray(b); n[0::4], n[1::4], n[2::4], n[3::4] = b[3::4], b[2::4], b[1::4], b[0::4]
print(' '.join(hashlib.sha1(x).hexdigest() for x in (b, bytes(v), bytes(n))))
EOF
)
    rom=$(on "for f in /mnt/SDCARD/Roms/N64/*; do [ -f \"\$f\" ] && [ \$(wc -c < \"\$f\") = 67108864 ] && echo \"\$(sha1sum \"\$f\" | cut -d' ' -f1) \$f\"; done; true" |
        awk -v h="$hashes" 'BEGIN{split(h,a," ")} $1==a[1]||$1==a[2]||$1==a[3]{sub(/^[^ ]* /,""); print; exit}')
    [ -n "$rom" ] || { echo "bench: no copy of the ROM in the card's Roms/N64"; exit 2; }
    qrom=$(printf "%s" "$rom" | sed "s/'/'\\\\''/g")
    echo "bench: $mode on $host at $khz kHz, $vis VIs; results in $out"
    on "cd $dev && (setsid sh bench-device.sh $mode $dout $khz $vis '$qrom' '${BENCH_ENV:-}' </dev/null >/dev/null 2>&1 &)"
fi
# Wait (the run goes on if the connection drops; BENCH_COLLECT=1 collects it later).
miss=0 t0=$(date +%s)
while :; do
    if s=$(on "cat $dout/done 2>/dev/null || echo running" 2>/dev/null); then
        miss=0
        [ "$s" = running ] || break
    else
        miss=$((miss + 1))
        [ $miss -lt 20 ] || { echo "bench: lost the SSH connection; collect later with BENCH_COLLECT=1"; exit 3; }
    fi
    sleep 30
done
echo "bench: done ($s) after $(( $(date +%s) - t0 )) s"
for f in run.log conker.log audio.log bench.log samples.txt rec.txt prof.bin; do
    on "cat $dout/$f 2>/dev/null" > "$out/$f" || true
done
for f in $(on "cd $dout && ls shot_*.ppm 2>/dev/null; true"); do on "cat $dout/$f" > "$out/$f"; done
log=$out/run.log; [ "$mode" = play ] && log=$out/conker.log
grep -m1 '^\[rom\].*SHA-1 checked' "$log" || echo "bench: WARNING: no [rom] ... SHA-1 checked line in $log"
python3 tools/miyoo/bench_table.py "$mode" "$out" | tee "$out/table.txt"
