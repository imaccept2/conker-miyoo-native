#!/bin/sh
# The first frame and address where the native port's memory really departs from the reference runtime's.
#   tools/miyoo/diverge.sh <first> <last> <step> [NAME=value ...]     graphics frames; NAME=value go to the native run
# 1. Builds the port, runs both sides with memory dumps at first, first+step, .. last (the native's in port/build/out,
#    the reference's in $REF_OUT, default ~/.cache/conker-ref/out-diverge; ~/.cache/conker-ref/out-shared is used when it has them all).
# 2. Compares each checkpoint (port/tools/mem_diverge.py, allowances in port/tools/mem_diverge.allow).
# 3. Narrows down between the last equal checkpoint and the first different one, with denser dumps, to one frame.
# 4. Lists that frame's first differences and the native writes to the first one between the frame before and it
#    (PORT_WATCH, port/platform/memdump.c), named with port-where.sh. Frame 0 is the start of the program.
# Needs about 2 retraces per graphics frame on each side; the native run uses PORT_SOFT_STUBS=1.
# Replays: DIVERGE_INPUT=<replay file> gives both sides the same input (PORT_INPUT, RT_INPUT with the input build,
# REF_WORK default ~/.cache/conker-ref-input) and never uses the shared dumps (made without input).
# DIVERGE_ZERO=1: both sides zero-fill each heap block when the game allocates it (PORT_ZERO_ALLOC, RT_ZERO_ALLOC with
# the build of tools/miyoo/ref-patches/rt-zeroalloc.patch, REF_WORK default ~/.cache/conker-ref-zero, which also has the
# input patch), so never-written heap bytes compare equal; test-only, never the shared dumps.
# PORT_MAX_SECONDS (default 1800) limits each native run.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -ge 3 ] || { sed -n '2,10p' "$0"; exit 2; }
first=$1 last=$2 step=$3; shift 3
extra="$*"  # NAME=value for the native runs (no spaces)
rin=
maxs=${PORT_MAX_SECONDS:-1800}
if [ -n "${DIVERGE_ZERO:-}" ]; then
    extra="$extra PORT_ZERO_ALLOC=1"
    rin="RT_ZERO_ALLOC=1"
    export REF_WORK=${REF_WORK:-$HOME/.cache/conker-ref-zero}
fi
if [ -n "${DIVERGE_INPUT:-}" ]; then
    extra="$extra PORT_INPUT=$DIVERGE_INPUT"
    rin="$rin RT_INPUT=$DIVERGE_INPUT"
    export REF_WORK=${REF_WORK:-$HOME/.cache/conker-ref-input}
fi
nout=$here/port/build/out
refout=${REF_OUT:-$HOME/.cache/conker-ref/out-diverge}
shared=$HOME/.cache/conker-ref/out-shared
[ -n "${DIVERGE_INPUT:-}${DIVERGE_ZERO:-}" ] && shared=/nonexistent
log=$here/port/build/diverge.log
cmp="python3 $here/port/tools/mem_diverge.py"
mkdir -p "$nout" "$refout"
: > "$log"
name() { printf 'ram_%05d.bin' "$1"; }

"$here/tools/miyoo/port-build.sh" > "$here/port/build/build.log" 2>&1
grep -q "^link OK" "$here/port/build/build.log" || { echo "build failed: port/build/build.log"; exit 1; }

# dumps <frames...>: both sides' dumps at those frames (reference: the shared ones when all are there)
dumps() {
    list=$(echo "$@" | tr ' ' ',')
    max=$(echo "$@" | tr ' ' '\n' | sort -n | tail -1)
    vis=$((max * 2 + 24))
    rm -f "$nout"/ram_*.bin
    # shellcheck disable=SC2086
    PORT_MAX_SECONDS=$maxs "$here/tools/miyoo/port-run.sh" "$vis" PORT_SOFT_STUBS=1 PORT_RAMDUMP="$list" $extra \
        >> "$log" 2>&1 || true
    ref=$shared
    for f in "$@"; do
        [ -f "$shared/$(name "$f")" ] && [ "$(wc -c < "$shared/$(name "$f")")" -eq 8388608 ] || { ref=$refout; break; }
    done
    if [ "$ref" = "$refout" ]; then
        rm -f "$refout"/ram_*.bin
        REF_OUT=$refout "$here/tools/miyoo/ref-run.sh" "$vis" RT_RAMDUMP="$list" RT_SHOT_DIR=/out $rin >> "$log" 2>&1 || true
    fi
}
# compare <frame>: prints the mem_diverge -q line; status 0 if there are no real differences
compare() {
    [ -f "$nout/$(name "$1")" ] || { echo "no native dump (the port stopped before frame $1: port/build/diverge.log)"; return 2; }
    [ -f "$ref/$(name "$1")" ] || { echo "no reference dump"; return 2; }
    out=$($cmp -q "$nout/$(name "$1")" "$ref/$(name "$1")")
    echo "$out"
    case "$out" in "DIFF 0"*) return 0 ;; *) return 1 ;; esac
}
frames=""
f=$first
while [ "$f" -le "$last" ]; do frames="$frames $f"; f=$((f + step)); done
# shellcheck disable=SC2086
dumps $frames
lo=0 hi=""
for f in $frames; do
    if line=$(compare "$f"); then st=0; else st=$?; fi
    echo "frame $f: $line"
    [ $st -eq 2 ] && exit 1
    if [ $st -eq 0 ]; then lo=$f; else hi=$f; break; fi
done
[ -n "$hi" ] || { echo "no real differences at frames $first..$last (step $step)"; exit 0; }
echo "first checkpoint with real differences: $hi (last equal: ${lo})"

# narrow down: frames between lo and hi, every one when 24 or fewer, else about 12 evenly spaced
while [ $((hi - lo)) -gt 1 ]; do
    gap=$((hi - lo))
    if [ $gap -le 25 ]; then s=1; else s=$(((gap + 11) / 12)); fi
    frames="" f=$((lo + s))
    while [ "$f" -lt "$hi" ]; do frames="$frames $f"; f=$((f + s)); done
    [ $lo -gt 0 ] && frames="$lo$frames"
    frames="$frames $hi"
    # shellcheck disable=SC2086
    dumps $frames
    newlo=$lo newhi=$hi
    for f in $frames; do
        if line=$(compare "$f"); then st=0; else st=$?; fi
        [ $st -eq 2 ] && { echo "frame $f: $line"; exit 1; }
        if [ $st -eq 0 ]; then newlo=$f; else newhi=$f; break; fi
    done
    [ $newhi -eq $hi ] && [ $newlo -eq $lo ] && { echo "frame $hi: equal now (not reproducible?)"; exit 1; }
    lo=$newlo hi=$newhi
    echo "narrowed: frame $lo equal, frame $hi differs"
done

# the first frame with real differences, and the one before (frame 0: the start of the program)
frames="$hi"
[ $lo -gt 0 ] && frames="$lo $hi"
# shellcheck disable=SC2086
dumps $frames
echo "first frame with real differences: $hi (frame $lo equal)"
$cmp -n 10 "$nout/$(name "$hi")" "$ref/$(name "$hi")" | tail -n +2
line=$($cmp -q "$nout/$(name "$hi")" "$ref/$(name "$hi")")
naddr=$(echo "$line" | awk '{print $4}') raddr=$(echo "$line" | awk '{print $5}')
where=$(echo "$line" | sed 's/^DIFF [0-9]* first [0-9a-f]* [0-9a-f]* //; s/: native.*//')
if [ $lo -gt 0 ]; then
    rv=$(python3 -c "import struct,sys; d=open(sys.argv[1],'rb').read(); print('%08x' % struct.unpack_from('>I', d, int(sys.argv[2],16)-0x80000000)[0])" "$ref/$(name "$lo")" "$raddr")
    echo "reference at $raddr: frame $lo $rv"
fi

# the native writes to it between the two frames (the dumps of both frames stay for a closer look)
wlog=$here/port/build/watch.log
# shellcheck disable=SC2086
PORT_MAX_SECONDS=$maxs "$here/tools/miyoo/port-run.sh" $((hi * 2 + 24)) PORT_SOFT_STUBS=1 PORT_WATCH="$naddr,$lo,$hi" $extra \
    > "$wlog" 2>&1 || true
n=$(grep -c "^\[watch\] frame [0-9]* write" "$wlog" || true)
echo "native writes to $naddr ($where) from frame $lo to $hi: $n"
if [ "$n" -gt 0 ]; then
    $cmp -w "$wlog"
else
    grep "^\[watch\]" "$wlog" | tail -2 | sed 's/^/  /'
    echo "  no native write to it: the reference writes it and the port does not (or the port wrote it earlier)"
fi
echo "dumps: port/build/out/$(name "$hi"), ~/${ref#"$HOME"/}/$(name "$hi")$([ $lo -gt 0 ] && echo " (and frame $lo)"); log: port/build/diverge.log"
