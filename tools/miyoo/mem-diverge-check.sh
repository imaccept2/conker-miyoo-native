#!/bin/sh
# Checks port/tools/mem_diverge.py against a dump pair known to be equal: the no-input intro at graphics frame 400
# (native: a fresh run of the current build; reference: ~/.cache/conker-ref/out-shared/ram_00400.bin). Also checks
# that the symbol naming of pointers works: every native function's address names the N64 function of that name.
#   tools/miyoo/mem-diverge-check.sh [frame]       prints "mem_diverge check OK" or the first difference
# Frames 100..400 compare clean; from 500 the intro has real heap differences (actor data).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
f=${1:-400}
dump=$(printf 'ram_%05d.bin' "$f")
ref=$HOME/.cache/conker-ref/out-shared/$dump
[ -f "$ref" ] || { echo "no reference dump $ref"; exit 2; }
"$here/tools/miyoo/port-build.sh" > "$here/port/build/build.log" 2>&1
grep -q "^link OK" "$here/port/build/build.log" || { echo "build failed: port/build/build.log"; exit 1; }
rm -f "$here/port/build/out/$dump"
"$here/tools/miyoo/port-run.sh" $((f * 2 + 24)) PORT_SOFT_STUBS=1 PORT_RAMDUMP="$f" > "$here/port/build/run.log" 2>&1 || true
[ -f "$here/port/build/out/$dump" ] || { echo "no native dump: port/build/run.log"; exit 1; }
cd "$here"
python3 -c "
import sys; sys.path.insert(0, 'port/tools')
import mem_diverge as m
c = m.Compare(sys.argv[1], sys.argv[2])
rf = {s[0]: s[1] for s in c.rsyms if s[4] == 2 and s[3]}
fn = [(s[1], rf[s[0]]) for s in c.nsyms if s[4] == 2 and s[3] and s[0] in rf and s[2]]
bad = [hex(n) for n, r in fn if not c.same_symbol(n, r)]
print(f'{len(fn)} functions named by symbol, {len(bad)} not' + (': ' + ' '.join(bad[:5]) if bad else ''))
sys.exit(1 if bad or not fn else 0)
" "port/build/out/$dump" "$ref"
out=$(python3 port/tools/mem_diverge.py -q "port/build/out/$dump" "$ref")
case "$out" in
"DIFF 0"*) echo "mem_diverge check OK (frame $f: $out)" ;;
*) echo "mem_diverge check FAILED at frame $f: $out"; exit 1 ;;
esac
