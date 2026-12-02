#!/bin/sh
# Name the functions and source lines of addresses in the port program: tools/miyoo/port-where.sh 7f188df8 ...
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
exec docker run --rm --platform linux/amd64 --network none -v "$here":/src -w /src conker-miyoo-gcc \
    arm-linux-gnueabihf-addr2line -f -i -e port/build/conker-port.elf "$@"
