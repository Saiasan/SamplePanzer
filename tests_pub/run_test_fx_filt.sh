#!/bin/sh
# Build and run the unit tests of the filter / dynamics / drive effects
# (host gcc). Usage, from stmpc/: sh tests_pub/run_test_fx_filt.sh
# CFLAGS overrides the optimisation flags (default -O2 -ffast-math).
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_fx_filt.$$"
CF="${CFLAGS:--O2 -ffast-math}"
gcc -std=gnu99 $CF -Wall -Wextra -Isrc_pub tests_pub/test_fx_filt.c \
    src_pub/sp_fx_grp_filt.c src_pub/sp_fx_eqcomp.c src_pub/sp_fx_distortion.c \
    src_pub/sp_fx_resfilter.c src_pub/sp_fx_phonograph.c src_pub/sp_fx_lofi.c \
    src_pub/sp_fx_chstrip.c src_pub/sp_fx_wah.c src_pub/sp_fx_multifilter.c \
    src_pub/sp_fx_tonecontrol.c src_pub/sp_fx_parameq.c src_pub/sp_fx_preamp.c \
    src_pub/sp_fx_limiter.c src_pub/sp_fx_compressor.c src_pub/sp_fx_overdrive.c \
    src_pub/sp_fx_crusher.c src_pub/sp_dsp.c -lm -o "$OUT"
rc=0
"$OUT" || rc=$?
rm -f "$OUT" "$OUT.exe"
exit $rc
