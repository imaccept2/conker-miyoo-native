#!/bin/sh
# The renderer's profile, made again in one command (PGO, port/tools/gfx_build.py):
#   tools/miyoo/pgo.sh          the instrumented build (PORT_PGO=gen), the recorded session devrun1 run headless on
#                               the Miyoo with every frame drawn (tools/miyoo/bench.sh headless, tag pgo-gen), the
#                               counts fetched into port/gfx/pgo/<source>.gcda with each source's SHA-1 as compiled
#                               (<source>.sha1), then the normal build, which uses them
#   tools/miyoo/pgo.sh fetch    only the fetch and the normal build, for a run already made (after a lost connection;
#                               the counts are still in /mnt/SDCARD/Conker/pgo/gcda if the run ended well)
# When: after a change to the renderer's sources (port/gfx). The build's "PGO:" line names the sources that changed
# since the profile; those are compiled exactly as without one (no gain, no harm) until this is run again. After it:
# the gates (gate.sh quick, gate-shots.sh devrun1, also with PORT_ASYNC_DRAW=1), then commit port/gfx/pgo (execution
# counts of our own code and seven SHA-1s: no game data, no paths).
# Time: two builds of the renderer on the Mac (a few minutes each) and one device run that holds bench.sh's claim for
# about 21 minutes (11,700 frames; the counting makes the run 2.7 times slower than the plain 7.5 minutes), plus the
# wait for the device if another run holds the claim (retried once a minute here) and the wait before each build
# while the Mac's 1-minute load is 8 or more.
# Settings: PGO_FRAMES (the run's last frame, default 11700: the throne room, the vomit and the rain; the instrumented
# run must end inside bench-device.sh's 3600 s), BENCH_KHZ (bench.sh's clock; the counts do not depend on it),
# PGO_ENV (extra environment for the run, default PORT_ASYNC_DRAW=1: the render thread's path as play mode runs it,
# deterministic and with the same pictures, so the copy of a task's inputs, its walk and the address look-ups are
# counted too; without it they were never run in the profile and so compiled for size. PGO_ENV= for the inline run).
# Device: bench.sh's folder and /mnt/SDCARD/Conker/pgo (the counts; removed at the end). A run that does not end well
# (a stop, the time limit) writes no counts: the old profile stays as it is.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
dev=/mnt/SDCARD/Conker/pgo
host=$(tools/miyoo/device-host.sh)
work=port/build/pgo
on() { ssh -o BatchMode=yes -o ConnectTimeout=10 "$host" "$@"; }
fail() { echo "pgo: $*"; echo "PGO FAILED"; exit 1; }
# no build while the Mac's 1-minute load is 8 or more
calm() { while [ "$(uptime | sed 's/.*averages*: *//' | cut -d' ' -f1 | cut -d. -f1)" -ge 8 ]; do sleep 20; done; }
mkdir -p "$work"
on true 2>/dev/null || fail "no SSH connection to the device"

if [ "${1:-}" != fetch ]; then
    calm
    PORT_PGO=gen PORT_BUILD_JOBS=${PORT_BUILD_JOBS:-3} tools/miyoo/port-build.sh > "$work/gen-build.log" 2>&1 || true
    grep -q "^link OK" "$work/gen-build.log" || { tail -20 "$work/gen-build.log"; fail "the instrumented build failed"; }
    cp port/build/conker-port.elf "$work/conker-port.gen.elf"
    # what was instrumented: each source's SHA-1 as compiled (gfx_build.py wrote them), kept with the program that runs
    rm -rf "$work/gen-sha1" && mkdir -p "$work/gen-sha1" && cp port/build/gfx/*.gen.sha1 "$work/gen-sha1/"
    on "rm -rf $dev/gcda && mkdir -p $dev/gcda"
    while :; do
        rc=0
        BENCH_TAG=pgo-gen BENCH_FRAMES=${PGO_FRAMES:-11700} BENCH_ENV="GCOV_PREFIX=$dev/gcda GCOV_PREFIX_STRIP=99 ${PGO_ENV-PORT_ASYNC_DRAW=1}" \
            tools/miyoo/bench.sh headless "$work/conker-port.gen.elf" > "$work/gen-run.log" 2>&1 || rc=$?
        [ $rc = 2 ] && grep -q "wait and retry" "$work/gen-run.log" || break
        echo "pgo: the device is busy; again in 60 s"
        sleep 60
    done
    grep "^bench: done" "$work/gen-run.log" || { tail -5 "$work/gen-run.log"; fail "the run did not end (see $work/gen-run.log)"; }
fi

# The counts: one file per renderer object, named after it (<source>.gen.gcda); all or nothing.
rm -rf "$work/new" && mkdir -p "$work/new"
names=$(on "cd $dev/gcda 2>/dev/null && ls *.gen.gcda 2>/dev/null; true")
[ -n "$names" ] || fail "no counts on the device ($dev/gcda): the run did not end well (port/build/bench/headless-pgo-gen/run.log)"
for f in $names; do
    on "cat $dev/gcda/$f" > "$work/new/${f%.gen.gcda}.gcda"
    [ "$(head -c 4 "$work/new/${f%.gen.gcda}.gcda")" = adcg ] || fail "$f is not a counts file"
    cp "$work/gen-sha1/${f%.gcda}.sha1" "$work/new/${f%.gen.gcda}.sha1" || fail "no SHA-1 of the instrumented ${f%.gen.gcda} (the instrumented build was not made here)"
done
mkdir -p port/gfx/pgo
rm -f port/gfx/pgo/*.gcda port/gfx/pgo/*.sha1
cp "$work"/new/*.gcda "$work"/new/*.sha1 port/gfx/pgo/
on "rm -rf $dev/gcda; rmdir $dev 2>/dev/null; true"
echo "pgo: $(ls port/gfx/pgo/*.gcda | wc -l | tr -d ' ') profile files in port/gfx/pgo"

calm
PORT_BUILD_JOBS=${PORT_BUILD_JOBS:-3} tools/miyoo/port-build.sh > "$work/use-build.log" 2>&1 || true
grep "^PGO:" "$work/use-build.log" || true
grep -q "^link OK" "$work/use-build.log" || { tail -20 "$work/use-build.log"; fail "the build with the profile failed"; }
echo "PGO OK (port/build/conker-port.elf uses the new profile; next: the gates, then commit port/gfx/pgo)"
