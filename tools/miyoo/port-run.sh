#!/bin/sh
# Run the native port headless on the ARM test runner (Debian buster for armv7 under emulation).
#   tools/miyoo/port-run.sh <VIs> [NAME=value ...]      e.g. PORT_SHOT=100,300
# Pictures and dumps go to port/build/out (git-ignored). Nothing leaves the machine.
# PORT_INPUT=<file> (a path on this machine, e.g. tools/miyoo/replays/skip-intro.txt) is mounted for the run.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
vis=$1; shift
mkdir -p "$here/port/build/out"
envs="-e PORT_OUT=/src/port/build/out -e PORT_MAX_SECONDS=${PORT_MAX_SECONDS:-600}"
for kv in "$@"; do
    case $kv in
    PORT_INPUT=*)
        f=${kv#PORT_INPUT=}
        f=$(cd "$(dirname "$f")" && pwd)/$(basename "$f")
        envs="$envs -v $f:/input.txt:ro -e PORT_INPUT=/input.txt" ;;
    *) envs="$envs -e $kv" ;;
    esac
done
exec docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src $envs \
    docker.io/arm32v7/debian:buster-slim /src/port/build/conker-port.elf /src/baserom.us.z64 "$vis"
