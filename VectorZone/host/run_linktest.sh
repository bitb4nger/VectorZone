#!/bin/sh
# Build LinkTest for the PC harness and run it: run_linktest.sh FRAMES OUTDIR EVERY INPUT [SNAPS]
# Run two at once with VZ_NODE=0 / VZ_NODE=1 and VZ_PACE_MS=33 (real time);
# VZ_DROP=percent and VZ_MUTE=from,to (seconds) fake a bad link.
set -e
D=$(cd "$(dirname "$0")" && pwd)
g++ -O2 -DVZ_HOST -I "$D" -I "$D/../LinkTest" -x c++ -o "$D/linktest" "$D/../LinkTest/LinkTest.ino" -x none "$D/shim.cpp" "$D/link_host.cpp" "$D/lt_main.cpp"
mkdir -p "$2"
"$D/linktest" "$@"
