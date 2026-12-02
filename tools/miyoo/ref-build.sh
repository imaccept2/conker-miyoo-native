#!/bin/sh
# Build the reference runtime (the earlier experiment's recompiled game, ~/conker/miyoo-port/port, read only)
# for 32-bit ARM, statically linked, into $HOME/.cache/conker-ref. Everything it generates comes from the ROM
# and stays outside the repository.
#
#   tools/miyoo/ref-build.sh            then: tools/miyoo/ref-run.sh <frames> [env...]
#
# REF_WORK=<folder> builds into that folder instead (seeded from $HOME/.cache/conker-ref's recompiled code when
# it has none yet), so a patched build can sit beside the shared one; ref-run.sh takes the same REF_WORK.
# The patches in tools/miyoo/ref-patches/*.patch are applied to the copied source, in name order (each does
# nothing unless its switch is set, e.g. RT_INPUT).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
src=${CONKER_REF_SRC:-$HOME/conker/miyoo-port/port}
work=${REF_WORK:-$HOME/.cache/conker-ref}
image=conker-ref-arm64
if ! docker image inspect "$image" >/dev/null 2>&1; then
    docker build --platform linux/arm64 -t "$image" -f "$here/tools/miyoo/toolchain/Containerfile.ref" "$here/tools/miyoo/toolchain"
fi
mkdir -p "$work/port"
seed=$HOME/.cache/conker-ref/port
if [ ! -d "$work/port/recomp_in" ] && [ -d "$seed/recomp_in" ] && [ "$seed" != "$work/port" ]; then
    cp -a "$seed/recomp_in" "$seed/build" "$work/port/"   # read only: the shared build stays as it is
fi
rsync -a --delete --exclude recomp_in --exclude build "$src/" "$work/port/"
cp "$here/port/platform/calltrace_fns.h" "$work/port/rt/"   # RT_CALLTRACE (rt-calltrace.patch): shared with the port
for p in "$here"/tools/miyoo/ref-patches/*.patch; do
    [ -f "$p" ] || continue
    patch -s -p1 -d "$work/port" < "$p"
done
cp "$here/baserom.us.z64" "$work/rom.z64"
docker run --rm --platform linux/arm64 -v "$work":/work -w /work/port "$image" sh -c '
  set -e
  [ -d /work/port/recomp_in/RecompiledFuncs ] || sh tools/setup_recomp.sh /work/rom.z64 /work/ref
  make -f Makefile.funcs -j"$(nproc)" ARCH=arma CC=arm-linux-gnueabihf-gcc
  make ARCH=arma CC=arm-linux-gnueabihf-gcc LDEXTRA=-static'
ls -l "$work/port/build/arma/conker_rt"
