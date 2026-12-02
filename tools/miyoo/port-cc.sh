#!/bin/sh
# Compile one C file of the port with the game's flags (a quick check; the full build is port-build.sh):
#   tools/miyoo/port-cc.sh port/hasm/<family>.c
# Needs only the repository (no ROM). The object goes to port/build/cc/.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -w /src \
    conker-miyoo-gcc python3 port/tools/build_port.py --compile-one "/src/$1"
