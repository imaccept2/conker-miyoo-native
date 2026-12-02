#!/bin/sh
# Test of the inflater's C rewrite (port/hasm/inflate.c, port/tests/inflate/inflate_test.c): unpacks every compressed
# asset of the ROM with the rewrite, the original routines recompiled by the reference runtime (~/.cache/conker-ref,
# built by tools/miyoo/ref-build.sh; read only) and puff, and compares the output and the inflater's work area.
#   tools/miyoo/inflate-test.sh
# Needs baserom.us.z64 and the N64 build's conker/build/conker.us.bin (the original's tables). Everything it builds
# goes to port/build/inflatetest/ (git-ignored).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
ref=${CONKER_REF_DIR:-$HOME/.cache/conker-ref}/port
[ -d "$ref/recomp_in/RecompiledFuncs" ] || { echo "no reference runtime at $ref (tools/miyoo/ref-build.sh)"; exit 1; }
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" \
    -v "$here":/src -v "$ref":/ref:ro -w /src conker-miyoo-gcc python3 port/tests/inflate/build.py
docker run --rm --platform linux/arm/v7 --network none -v "$here":/src:ro -w /src docker.io/arm32v7/debian:buster-slim \
    /src/port/build/inflatetest/inflate-test.elf /src/baserom.us.z64 /src/conker/build/conker.us.bin
