#!/bin/sh
# Usage, from stmpc/: SP_TEST_IR_DIR=<wav folder> sh tests_pub/run_test_conv_worker.sh
# CFLAGS overrides the flags (e.g. "-O1 -g -fsanitize=thread").
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_conv_worker.$$"
gcc -std=gnu99 ${CFLAGS:--O2 -ffast-math} -Wall -Wextra -Isrc_pub -Isrc_fmt tests_pub/test_conv_worker.c \
    src_pub/sp_fx_conv_reverb.c src_pub/sp_fx_acoustic_res.c tests_pub/stub_vpa.c -lpthread -lm -o "$OUT"
rc=0; "$OUT" || rc=$?
rm -f "$OUT" "$OUT.exe"; exit $rc
