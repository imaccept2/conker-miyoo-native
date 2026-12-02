#!/bin/sh
# The merge gate for the native port, in one command, from the checkout to test:
#   tools/miyoo/gate.sh [quick]
# N64 build byte-identical, the f2i test, intro 300/1200/2000 and skip-intro 1250/1500 identical to the reference,
# the leak scan, and the level replays to their ends without a stop. Prints one line per check and GATE OK or
# GATE FAILED. "quick" skips the f2i test. Logs in port/build/gate/. Needs ~/.cache/conker-ref (read only).
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
ref=$HOME/.cache/conker-ref
log=port/build/gate
mkdir -p "$log"
fail=0
say() { echo "gate: $*"; }
bad() { echo "gate: FAIL $*"; fail=1; }

tools/miyoo/n64-build.sh >"$log/n64.log" 2>&1
grep -q "N64 BUILD OK" "$log/n64.log" && say "N64 build OK" || bad "N64 build (see $log/n64.log)"

if [ "${1:-}" != quick ]; then
    tools/miyoo/f2i-test.sh >"$log/f2i.log" 2>&1 && say "f2i: $(tail -1 "$log/f2i.log")" || bad "f2i: $(tail -1 "$log/f2i.log")"
fi

tools/miyoo/port-build.sh >"$log/build.log" 2>&1 || { bad "port build (see $log/build.log)"; echo "GATE FAILED"; exit 1; }

python3 tools/miyoo/leak-scan.py >"$log/leak.log" 2>&1
say "leak scan: $(tail -1 "$log/leak.log")"

# The runs: intro and skip-intro with shots, the level replays without (fast); all at once, separate logs.
rm -f port/build/out/shot_00300.ppm port/build/out/shot_01200.ppm port/build/out/shot_02000.ppm \
      port/build/out/shot_01250.ppm port/build/out/shot_01500.ppm
PORT_MAX_SECONDS=2400 tools/miyoo/port-run.sh 4200 PORT_SHOT=300,1200,2000 >"$log/intro.log" 2>&1 &
PORT_MAX_SECONDS=2400 tools/miyoo/port-run.sh 3100 PORT_INPUT=tools/miyoo/replays/skip-intro.txt PORT_SHOT=1250,1500 >"$log/skip.log" 2>&1 &
wait
for r in chapter1:31700 windy:11600 barnboys:12000; do
    n=${r%%:*}; v=${r#*:}
    PORT_MAX_SECONDS=1800 tools/miyoo/port-run.sh "$v" PORT_INPUT=tools/miyoo/replays/$n.txt >"$log/$n.log" 2>&1 &
done
wait

cmp_shot() { # <native frame> <reference file>
    f=$(printf 'port/build/out/shot_%05d.ppm' "$1")
    [ -f "$f" ] || { bad "frame $1: no native shot"; return; }
    if r=$(python3 port/tools/frame_compare.py "$f" "$2" 2>&1); then say "frame $1: identical"
    else bad "frame $1: $(echo "$r" | tail -1)"; fi
}
cmp_shot 300 "$ref/out/shot_00300.ppm"
cmp_shot 1200 "$ref/out-shared/shot_01200.ppm"
cmp_shot 2000 "$ref/out-shared/shot_02000.ppm"
cmp_shot 1250 "$ref/out-skip/shot_01250.ppm"
cmp_shot 1500 "$ref/out-skip/shot_01500.ppm"

for r in chapter1:31700 windy:11600 barnboys:12000; do
    n=${r%%:*}; v=${r#*:}
    if grep -q "^\[port\] $v VIs" "$log/$n.log"; then say "$n: ran to the end ($(grep -o 'heap hash [0-9A-F]*' "$log/$n.log"))"
    else bad "$n: stopped: $(grep -v '^\[input\]' "$log/$n.log" | tail -2 | tr '\n' ' ')"; fi
done

[ $fail = 0 ] && echo "GATE OK" || echo "GATE FAILED"
exit $fail
