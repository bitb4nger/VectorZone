#!/bin/sh
# Build the PC harness and run it: run.sh FRAMES OUTDIR EVERY INPUT [SNAPS]
# Link battle: run two at once with VZ_NODE=0 and VZ_NODE=1 and VZ_PACE_MS=10
# (see the README).
set -e
D=$(cd "$(dirname "$0")" && pwd)
g++ -O2 -DVZ_HOST -I "$D" -o "$D/sim" "$D/../../Game.cpp" "$D/shim.cpp" "$D/link_host.cpp"
mkdir -p "$2"
"$D/sim" "$@"
