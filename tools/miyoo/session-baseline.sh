#!/bin/sh
# Keep an approved run of a session replay (a session recorded on the device, tools/miyoo/replays/devrun*.txt) as its gate baseline:
#   tools/miyoo/session-baseline.sh <replay> <run folder>     e.g. devrun1 port/build/out-devrun1
# Copies the run's shot_*.ppm into ~/.cache/conker-ref/out-session/<replay>/ (outside the repository) with a SHA1SUMS list.
# Only after the shots have been looked at and the run approved. gate-shots.sh then compares later runs (depth on) with it.
set -eu
[ $# = 2 ] || { echo "usage: $0 <replay> <run folder>" >&2; exit 2; }
dst=$HOME/.cache/conker-ref/out-session/$1
ls "$2"/shot_*.ppm >/dev/null
[ ! -e "$dst" ] || { echo "$dst exists: move it away first" >&2; exit 1; }
mkdir -p "$dst"
cp "$2"/shot_*.ppm "$dst"/
(cd "$dst" && shasum shot_*.ppm > SHA1SUMS)
echo "baseline: $(ls "$dst"/shot_*.ppm | wc -l | tr -d ' ') shots in ~/.cache/conker-ref/out-session/$1"
