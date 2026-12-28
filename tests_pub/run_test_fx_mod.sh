#!/bin/sh
# Build and run the unit tests of the modulation / delay effects (host gcc).
# Usage, from stmpc/: sh tests_pub/run_test_fx_mod.sh
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/test_fx_mod.$$"
gcc -std=gnu99 -O2 -ffast-math -Wall -Wextra -Isrc_pub -Isrc_fmt tests_pub/test_fx_mod.c \
    src_pub/sp_fx_grp_mod.c src_pub/sp_fx_stereo_echo.c src_pub/sp_fx_tremolo.c \
    src_pub/sp_fx_auto_pan.c src_pub/sp_fx_flanger.c src_pub/sp_fx_stereo_chorus.c \
    src_pub/sp_fx_am_modulation.c src_pub/sp_fx_fm_modulation.c src_pub/sp_fx_multi_chorus.c \
    src_pub/sp_fx_leslie.c src_pub/sp_fx_envelope_flanger.c src_pub/sp_fx_phaser.c src_pub/sp_fx_vibe_chorus.c src_pub/sp_fx_amp_sim.c src_pub/sp_fx_lamp_tremolo.c src_pub/sp_fx_vibe_pedal.c src_pub/sp_fx_small_phazer.c src_pub/sp_fx_pedal_flanger.c \
    src_pub/sp_fx_leslie147.c tests_pub/stub_vpa.c \
    src_pub/sp_dsp.c -lpthread -lm -o "$OUT"
rc=0
"$OUT" || rc=$?
rm -f "$OUT" "$OUT.exe"
exit $rc
