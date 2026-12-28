#!/bin/sh
# Build and run the standalone test of the PS-TS reader (lot L4) (host gcc).
# Usage, from stmpc/: sh tests_pub/run_test_sp_psts.sh
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_sp_psts.$$"
gcc -std=gnu99 -O2 -ffast-math -Wall -Wextra -Isrc_pub -Isrc_ui tests_pub/test_sp_psts.c src_pub/sp_voice.c src_pub/sp_psts.c src_pub/sp_dsp.c -lm -o "$OUT"
set +e
"$OUT"
rc=$?
rm -f "$OUT" "$OUT.exe"
exit $rc
