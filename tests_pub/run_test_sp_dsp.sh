#!/bin/sh
# Build and run the standalone test of sp_dsp / sp_fx_chain (host gcc).
# Usage, from stmpc/: sh tests_pub/run_test_sp_dsp.sh
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_sp_dsp.$$"
gcc -std=gnu99 -O2 -ffast-math -Wall -Wextra -Isrc_pub -Isrc_ui tests_pub/test_sp_dsp.c src_pub/sp_dsp.c -lm -o "$OUT"
"$OUT"
rc=$?
rm -f "$OUT" "$OUT.exe"
exit $rc
