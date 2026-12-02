#!/bin/sh
# Run a Miyoo (32-bit ARM, glibc 2.28) binary on the Mac: Debian buster for armv7 under the
# emulation Docker Desktop provides. No network. The checkout is mounted at /src.
#
#   tools/miyoo/arm-run.sh <path inside the checkout> [args...]
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
exec docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src \
    docker.io/arm32v7/debian:buster-slim "$@"
