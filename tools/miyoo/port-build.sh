#!/bin/sh
# Build the Miyoo port target (all C compiled for ARM, linked with generated stubs).
# Runs port/tools/build_port.py in the conker-miyoo-gcc image, offline. Reports go to port/build/.
# PORT_COVERAGE=1: the instrumented build (port/hasm call counts, port/tools/hasm_coverage.py).
# PORT_PGO=0: the renderer without its profile; PORT_PGO=gen: its instrumented build (tools/miyoo/pgo.sh).
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
image=conker-miyoo-gcc
if ! docker image inspect "$image" >/dev/null 2>&1; then
    docker build --platform linux/amd64 -t "$image" -f "$here/tools/miyoo/toolchain/Containerfile.miyoo" "$here/tools/miyoo/toolchain"
fi
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" \
    ${PORT_COVERAGE:+-e PORT_COVERAGE=$PORT_COVERAGE} ${PORT_BUILD_JOBS:+-e PORT_BUILD_JOBS=$PORT_BUILD_JOBS} ${PORT_PGO:+-e PORT_PGO=$PORT_PGO} -v "$here":/src -w /src "$image" python3 port/tools/build_port.py
