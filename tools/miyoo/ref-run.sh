#!/bin/sh
# Run the reference runtime (tools/miyoo/ref-build.sh) headless on the ARM test runner.
#   tools/miyoo/ref-run.sh <VIs> [NAME=value ...]     e.g. RT_SHOT=100,300 RT_SHOT_DIR=/out
# /out is $REF_OUT, default $HOME/.cache/conker-ref/out (pictures, memory dumps). Agents running at the same time
# each set their own REF_OUT. Nothing leaves the machine.
# REF_WORK=<folder> runs the build in that folder (ref-build.sh's REF_WORK), default $HOME/.cache/conker-ref.
# RT_INPUT=<file> (a path on this machine, e.g. tools/miyoo/replays/skip-intro.txt) is mounted for the run.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
work=${REF_WORK:-$HOME/.cache/conker-ref}
vis=$1; shift
out=${REF_OUT:-$work/out}
mkdir -p "$out"
envs=""
for kv in "$@"; do
    case $kv in
    RT_INPUT=*)
        f=${kv#RT_INPUT=}
        f=$(cd "$(dirname "$f")" && pwd)/$(basename "$f")
        envs="$envs -v $f:/input.txt:ro -e RT_INPUT=/input.txt" ;;
    *) envs="$envs -e $kv" ;;
    esac
done
exec docker run --rm --platform linux/arm/v7 --network none -v "$work":/work -v "$out":/out -w /work \
    $envs docker.io/arm32v7/debian:buster-slim /work/port/build/arma/conker_rt /work/rom.z64 "$vis"
