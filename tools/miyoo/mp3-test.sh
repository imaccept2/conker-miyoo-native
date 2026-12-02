#!/bin/sh
# Bit-exact test of the MP3 decoder's C rewrite (port/hasm/mp3.c) against the original routines recompiled by
# the reference runtime (~/.cache/conker-ref, built by tools/miyoo/ref-build.sh; read only). Decodes MP3 tracks
# of the ROM (table 22) with the game's decoder twice, once on the rewrite and once on the originals, and
# compares every routine call, every output sample and the decoder's whole state after every frame.
#   tools/miyoo/mp3-test.sh [max frames per track, 0 = all] [track ids...]
# Needs baserom.us.z64 and the N64 build's conker/build/conker.us.bin (the originals' float constants).
# Everything it builds goes to port/build/mp3test/ (git-ignored).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
ref=${CONKER_REF_DIR:-$HOME/.cache/conker-ref}/port
frames=${1:-0}
[ $# -gt 0 ] && shift
tracks=${*:-0 5 50 175 204 210 290 292} # 24, 32, 40 and 48 kbps; 29 of the Huffman tables
[ -d "$ref/recomp_in/RecompiledFuncs" ] || { echo "no reference runtime at $ref (tools/miyoo/ref-build.sh)"; exit 1; }
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" \
    -v "$here":/src -v "$ref":/ref:ro -w /src conker-miyoo-gcc python3 port/tests/mp3/build.py
# shellcheck disable=SC2086
docker run --rm --platform linux/arm/v7 --network none -v "$here":/src:ro -w /src docker.io/arm32v7/debian:buster-slim \
    /src/port/build/mp3test/mp3-test.elf /src/baserom.us.z64 /src/conker/build/conker.us.bin "$frames" $tracks
