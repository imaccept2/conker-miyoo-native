#!/bin/sh
# Build the N64 ROM natively on Apple silicon (no x86-64 emulation) and check it is byte-identical.
#
#   tools/miyoo/n64-build.sh [checkout]      (default: the repository this script is in)
#
# Needs Docker and baserom.us.z64 (your own ROM, sha1 4cbadd3c...) in the checkout's root. The build
# runs with --network none: nothing the build reads or writes can leave the machine. The toolchain
# image (tools/miyoo/toolchain/Containerfile.arm64) is built once, with network, if it is missing.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
tree=$(cd "${1:-$here}" && pwd)
image=conker-n64-arm64
rom_sha=4cbadd3c4e0729dec46af64ad018050eada4f47a

[ -f "$tree/baserom.us.z64" ] || { echo "missing $tree/baserom.us.z64 (copy your ROM there; git ignores it)"; exit 1; }
[ "$(shasum "$tree/baserom.us.z64" | cut -c1-40)" = "$rom_sha" ] || { echo "baserom.us.z64 has the wrong sha1"; exit 1; }

if ! docker image inspect "$image" >/dev/null 2>&1; then
    echo "building toolchain image $image (one time, needs network)..."
    docker build --platform linux/arm64 -t "$image" -f "$here/tools/miyoo/toolchain/Containerfile.arm64" "$here"
fi

start=$(date +%s)
docker run --rm --platform linux/arm64 --network none --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$tree":/conker -w /conker "$image" \
    bash -c 'python3 tools/toolchain/patch_splat.py && make extract && make -C conker extract &&
             make -C conker -j"$(nproc)" && make -C conker replace && make -j"$(nproc)"'
echo "build time: $(( $(date +%s) - start )) s"

got=$(shasum "$tree/build/conker.us.z64" | cut -c1-40)
if [ "$got" = "$rom_sha" ]; then
    echo "N64 BUILD OK: build/conker.us.z64 is byte-identical ($got)"
else
    echo "N64 BUILD MISMATCH: build/conker.us.z64 sha1 $got"
    exit 2
fi
