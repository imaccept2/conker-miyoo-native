#!/bin/sh
# Differential test of a hand-written family's C rewrite (port/hasm) against the reference runtime's recompiled
# original, function by function, bit for bit (port/tests/hasm_fuzz: build.py, harness.h, functions.md):
#   tools/miyoo/hasm-fuzz.sh <family> [NAME=value ...]     family: math, collision, bones, cull, effects, script
#   e.g. tools/miyoo/hasm-fuzz.sh math HASM_FUZZ_CASES=20000 HASM_FUZZ_ONLY=math_sin,math_cos
# Prints PASS/FAIL per function with the first failing input (normal and edge inputs apart). With
# HASM_FUZZ_MIPS_COMPARE=1 in the environment the reference's c.ult/c.ule get their MIPS meaning (true when unordered;
# the recompiler makes them < and <=), to tell its NaN differences from the rewrite's. Needs the reference
# runtime's generated sources (tools/miyoo/ref-build.sh; ~/.cache/conker-ref, mounted read only) and the N64 build's
# code image conker/build/conker.us.bin (tools/miyoo/n64-build.sh). Output stays on this machine.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
fam=${1:?family: math, collision, bones, cull, effects, script}
shift
ref=${CONKER_REF_DIR:-$HOME/.cache/conker-ref}
if [ ! -d "$ref/port/recomp_in/RecompiledFuncs" ]; then
    echo "no reference runtime sources in $ref (tools/miyoo/ref-build.sh)"
    exit 2
fi
if [ ! -f "$here/conker/build/conker.us.bin" ]; then
    echo "no conker/build/conker.us.bin (tools/miyoo/n64-build.sh)"
    exit 2
fi
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -v "$ref":/ref:ro \
    -e HASM_FUZZ_MIPS_COMPARE="${HASM_FUZZ_MIPS_COMPARE:-}" -w /src conker-miyoo-gcc python3 port/tests/hasm_fuzz/build.py "$fam"
envs=""
for kv in "$@"; do envs="$envs -e $kv"; done
exec docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src $envs \
    docker.io/arm32v7/debian:buster-slim /src/port/build/hasm_fuzz/"$fam"/hasm-fuzz.elf /src/conker/build/conker.us.bin "$fam"
