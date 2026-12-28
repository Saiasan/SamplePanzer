#!/usr/bin/env bash
# Loads every sound of a library folder with the public engine and plays note 60
# (tests_pub/host_bank.c, engine.h only), in gcc:12; the library is mounted read-only.
# usage (from stmpc/): bash tests_pub/run_bank.sh <library folder>
# MPC_VST = the mpc-vst-plugins checkout (wrapper headers), see local.env.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
[ -f "$here/local.env" ] && . "$here/local.env"
MV="${MPC_VST:?set MPC_VST to the mpc-vst-plugins checkout}"
LIB="${1:?usage: run_bank.sh <library folder>}"
w() { (cd "$1" && pwd -W 2>/dev/null || pwd); }
SRC=$(sed -n 's/^SRC="\(.*\)"$/\1/p' "$here/tests_pub/run_setup_pub.sh")
MSYS_NO_PATHCONV=1 docker.exe run --rm -v "$(w "$here"):/w/stmpc" -v "$(w "$MV"):/w/mv:ro" -v "$(w "$LIB"):/banks:ro" \
  -w /w/stmpc gcc:12 /bin/bash -c "
set -e
gcc -std=gnu99 -O2 -Wall -D_DEFAULT_SOURCE -DMODULE_SUBDIR='\"library\"' -DHAS_LFO_BPM=1 -DSP_FX_GROUPS=1 \
  -DHAS_DISPLAY_REV=1 -DPARAM_TEXT_MAX=48 -Isrc_pub -Isrc_ui -I/w/mv/wrapper -o /tmp/host_bank tests_pub/host_bank.c \
  $SRC -lm -lpthread
mkdir -p /tmp/sp/plugins/SamplePanzer/library; echo /banks > /tmp/sp/plugins/samplepanzer-library.txt
/tmp/host_bank /tmp/sp/plugins/SamplePanzer/library /banks
"
