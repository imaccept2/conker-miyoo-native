#!/bin/sh
# The audio HLE's fast paths (port/audio/rsp_hle/alist.c ALIST_FAST, mp3.c MP3_FAST) against its original loops on pseudo-random
# commands (port/audio/test/alist_test.c): built twice, run under the ARM test runner, outputs compared.
#   port/audio/test/alist-test.sh      prints ALIST TEST OK or FAILED (files in port/build/alist-test/)
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../../.." && pwd)
out=port/build/alist-test
mkdir -p "$here/$out"
flags='-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -O2 -fno-pie -fsigned-char -fno-strict-aliasing -fwrapv'
flags="$flags -fcommon -ffp-contract=off -std=gnu11 -D_GNU_SOURCE -DPORT_NATURAL_ORDER -Iport/audio -static"
srcs='port/audio/test/alist_test.c port/audio/rsp_hle/alist.c port/audio/rsp_hle/audio.c port/audio/rsp_hle/memory.c port/audio/rsp_hle/mp3.c'
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -w /src \
    conker-miyoo-gcc sh -c "arm-linux-gnueabihf-gcc $flags $srcs -o $out/fast &&
                            arm-linux-gnueabihf-gcc $flags -DALIST_NO_FAST $srcs -o $out/slow"
docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src docker.io/arm32v7/debian:buster-slim \
    sh -c "$out/fast > $out/fast.txt && $out/slow > $out/slow.txt"
cd "$here"
paste "$out/fast.txt" "$out/slow.txt"
if cmp -s "$out/fast.txt" "$out/slow.txt" && [ -s "$out/fast.txt" ]; then echo "ALIST TEST OK"; else echo "ALIST TEST FAILED"; exit 1; fi
