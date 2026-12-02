#!/bin/sh
# Build the port, then run it headless on the ARM test runner (only if the build succeeded).
#   tools/miyoo/port-try.sh <VIs> [NAME=value ...]     log: port/build/run.log
#   PORT_COVERAGE=1: port/hasm call counts in port/build/out/hasm-coverage.txt (port/tools/hasm_coverage.py)
set -u
here=$(cd "$(dirname "$0")/../.." && pwd)
for kv in "$@"; do  # PORT_COVERAGE=1 as an argument (or in the environment): the instrumented build
    case $kv in PORT_COVERAGE=*) export "$kv" ;; esac
done
"$here/tools/miyoo/port-build.sh" > "$here/port/build/build.log" 2>&1
if ! grep -q "^link OK" "$here/port/build/build.log"; then
    grep -v "assertion fail" "$here/port/build/build.log" | tail -30
    exit 1
fi
tail -1 "$here/port/build/build.log"
PORT_MAX_SECONDS=${PORT_MAX_SECONDS:-100} "$here/tools/miyoo/port-run.sh" "$@" > "$here/port/build/run.log" 2>&1
echo "exit $?"
grep -v "^\[alloc\]\|^\[audio\]\|^  heap\|^  thread" "$here/port/build/run.log" | tail -6
chain=$(grep "call chain" "$here/port/build/run.log" | head -1 | sed 's/.*chain://')
[ -n "$chain" ] && "$here/tools/miyoo/port-where.sh" $chain | paste - - | head -10
pc=$(grep "signal 0\|time limit" "$here/port/build/run.log" | head -1 | grep -o "pc [0-9a-f]* lr [0-9a-f]*" | awk '{print "0x"$2, "0x"$4}')
[ -n "$pc" ] && "$here/tools/miyoo/port-where.sh" $pc | paste - -
exit 0
