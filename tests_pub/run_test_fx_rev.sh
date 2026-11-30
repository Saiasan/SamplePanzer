#!/bin/sh
# Build and run the unit tests of the reverb / cabinet / slicer effects
# (lot L8, host gcc). Usage, from stmpc/: sh tests_pub/run_test_fx_rev.sh
# CFLAGS overrides the optimisation flags (default -O2 -ffast-math).
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_fx_rev.$$"
CF="${CFLAGS:--O2 -ffast-math}"
gcc -std=gnu99 $CF -Wall -Wextra -Isrc_pub tests_pub/test_fx_rev.c \
    src_pub/sp_fx_grp_rev.c src_pub/sp_fx_slicer.c src_pub/sp_fx_plate_reverb.c \
    src_pub/sp_fx_hall_reverb.c src_pub/sp_fx_room_reverb.c src_pub/sp_fx_cabinet.c \
    src_pub/sp_fx_cabinet_tab.c src_pub/sp_fx_spring.c src_pub/sp_dsp.c -lm -o "$OUT"
rc=0
"$OUT" || rc=$?
rm -f "$OUT" "$OUT.exe"
exit $rc
