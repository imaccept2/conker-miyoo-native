#!/bin/sh
# Bit-exact test of the port's IDO float-to-integer conversions against the reference: tools/miyoo/f2i-test.sh [F2I_CASES=n]
# (port/tests/f2i: builds with the port's compiler, runs on the ARM runner; needs ~/.cache/conker-ref, read only).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
ref=${CONKER_REF_DIR:-$HOME/.cache/conker-ref}
[ -f "$ref/port/rt/recomp.h" ] || { echo "no reference runtime sources in $ref (tools/miyoo/ref-build.sh)"; exit 2; }
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -v "$ref":/ref:ro \
    -w /src conker-miyoo-gcc python3 port/tests/f2i/build.py
envs=""
for kv in "$@"; do envs="$envs -e $kv"; done
exec docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src $envs \
    docker.io/arm32v7/debian:buster-slim /src/port/build/f2i/f2i-test.elf
