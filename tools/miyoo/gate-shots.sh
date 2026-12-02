#!/bin/sh
# The level part of the merge gate, for changes that can affect levels: every reference shot of each level replay
# is taken natively and compared.   tools/miyoo/gate-shots.sh [replay ...]   (default: chapter1 windy barnboys load-save)
# GATE_COMPARE_ONLY=1 compares the shots already in port/build/out-<replay> without running.
# Reference shots: ~/.cache/conker-ref/out-replay1 (chapter1), out-chapters/<replay> (the others). load-save starts
# from the reference's chapter 1 save (out-chapters/load-save/eeprom-in.bin) and checks the save the game writes back
# (eeprom-out.bin); its frame 1700 (TV static, 81.5%) is left out of its reference set as a known open item. Each replay runs
# in parallel with its own output folder port/build/out-<replay>. Prints one line per shot and SHOTS OK / FAILED.
# Session replays (the sessions recorded on the Miyoo, tools/miyoo/replays/devrun*.txt) are compared against their own
# first run that the maintainer approved, kept in ~/.cache/conker-ref/out-session/<replay> (made by tools/miyoo/session-baseline.sh),
# and always run with depth on (CONKER_RAM_IMAGES unset, as the game is played), whatever the caller sets.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
ref=$HOME/.cache/conker-ref
[ $# -gt 0 ] || set -- chapter1 windy barnboys load-save
mkdir -p port/build/gate
[ -x port/build/conker-port.elf ] || tools/miyoo/port-build.sh >port/build/gate/build.log 2>&1
refdir() {
    case $1 in
    chapter1) echo "$ref/out-replay1" ;;
    devrun*) echo "$ref/out-session/$1" ;;
    *) echo "$ref/out-chapters/$1" ;;
    esac
}
ramimg() { case $1 in devrun*) ;; *) echo ${CONKER_RAM_IMAGES:+CONKER_RAM_IMAGES=$CONKER_RAM_IMAGES} ;; esac; }
for n in "$@"; do
    [ "${GATE_COMPARE_ONLY:-0}" = 1 ] && break
    d=$(refdir "$n")
    [ -d "$d" ] || { echo "shots: FAIL $n: no baseline folder $d"; continue; }
    shots=$(ls "$d" | sed -n 's/^shot_0*\([0-9][0-9]*\)\.ppm$/\1/p' | sort -n | tr '\n' ',' | sed 's/,$//')
    last=$(echo "$shots" | tr ',' '\n' | tail -1)
    rm -rf "port/build/out-$n"; mkdir -p "port/build/out-$n"
    save=
    if [ -f "$d/eeprom-in.bin" ]; then cp "$d/eeprom-in.bin" "port/build/out-$n/eeprom.bin"; save=PORT_SAVE=/src/port/build/out-$n/eeprom.bin; fi
    PORT_MAX_SECONDS=5400 tools/miyoo/port-run.sh $((last * 21 / 10 + 300)) PORT_INPUT=tools/miyoo/replays/$n.txt \
        PORT_SHOT="$shots" PORT_OUT=/src/port/build/out-$n $save $(ramimg "$n") \
        ${PORT_ASYNC_DRAW:+PORT_ASYNC_DRAW=$PORT_ASYNC_DRAW} >"port/build/gate/shots-$n.log" 2>&1 &
done
wait
fail=0
for n in "$@"; do
    d=$(refdir "$n")
    # A run of a stale binary (Docker's file sharing once served an older conker-port.elf) has no [rom] line.
    grep -q '^\[rom\].*SHA-1 checked' "port/build/gate/shots-$n.log" 2>/dev/null || { echo "shots: FAIL $n: no [rom] SHA-1 line in its log (stale binary?)"; fail=1; }
    for r in "$d"/shot_*.ppm; do
        b=$(basename "$r"); f="port/build/out-$n/$b"
        if [ ! -f "$f" ]; then echo "shots: FAIL $n $b: no native shot"; fail=1
        elif o=$(python3 port/tools/frame_compare.py "$f" "$r" "port/build/out-$n/side_$b.png" 2>&1); then echo "shots: $n $b identical"
        else echo "shots: DIFF $n $b: $(echo "$o" | tail -1)"; fail=1; fi
    done
    if [ -f "$d/eeprom-out.bin" ]; then
        if cmp -s "port/build/out-$n/eeprom.bin" "$d/eeprom-out.bin"; then echo "shots: $n save written back identical"
        else echo "shots: FAIL $n save written back differs"; fail=1; fi
    fi
done
[ $fail = 0 ] && echo "SHOTS OK" || echo "SHOTS FAILED"
exit $fail
