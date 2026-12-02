#!/bin/sh
# The in-game call trace of the state-dependent hand-written routines on both runtimes, compared call by call
# (port/platform/calltrace_fns.h says what is logged; port/tools/calltrace_diff.py compares).
#   tools/miyoo/calltrace.sh <first frame> <last frame> [replay]      e.g. 100 420 tools/miyoo/replays/skip-intro.txt
# Builds the port and runs it with PORT_CALLTRACE=<first>,<last>,full (log port/build/out/calltrace.txt), builds the
# reference with tools/miyoo/ref-patches/rt-calltrace.patch into REF_WORK (default ~/.cache/conker-ref-calltrace,
# seeded from the shared build, which stays as it is) and runs it with RT_CALLTRACE (log $REF_OUT/calltrace.txt,
# default ~/.cache/conker-ref/out-calltrace), then prints the comparison. Both run 2 retraces per frame + 20.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
a=$1 b=$2 replay=${3:-}
vis=$((2 * b + 20))
export REF_WORK=${REF_WORK:-$HOME/.cache/conker-ref-calltrace}
export REF_OUT=${REF_OUT:-$HOME/.cache/conker-ref/out-calltrace}
mkdir -p "$REF_OUT"
pin= rin=
[ -n "$replay" ] && pin="PORT_INPUT=$replay" rin="RT_INPUT=$replay"
"$here/tools/miyoo/port-try.sh" "$vis" PORT_CALLTRACE="$a,$b,full" $pin | head -3
"$here/tools/miyoo/ref-build.sh" > "$here/port/build/ref-build.log" 2>&1 || { tail -20 "$here/port/build/ref-build.log"; exit 1; }
rm -f "$REF_OUT/calltrace.txt"
"$here/tools/miyoo/ref-run.sh" "$vis" RT_CALLTRACE="$a,$b,full" $rin > "$here/port/build/ref-run.log" 2>&1
grep -h "FATAL" "$here/port/build/run.log" "$here/port/build/ref-run.log" | head -2
python3 "$here/port/tools/calltrace_diff.py" "$here/port/build/out/calltrace.txt" "$REF_OUT/calltrace.txt" --frames "$a,$b"
