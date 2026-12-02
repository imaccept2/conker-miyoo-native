#!/bin/sh
# Lists the locals GCC can see read before they are set, in every game C file and port/hasm rewrite, compiled with
# the port's own flags (port/tools/uninit_scan.py). Writes port/build/uninit.txt; takes about 3 minutes.
#   tools/miyoo/uninit-scan.sh
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$here/port/build"
exec docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -w /src \
    conker-miyoo-gcc python3 port/tools/uninit_scan.py
