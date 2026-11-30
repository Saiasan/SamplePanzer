#!/usr/bin/env bash
# Wrapper-like drive of the public build (defaults, poll thread, state reload) in gcc:12, library READ-ONLY at /banks.
# usage (Git Bash, from stmpc/): bash tests_pub/run_glide_pub.sh [library parent on Windows] [folder]
set -euo pipefail
for _e in "$(dirname "$0")/local.env" "$(dirname "$0")/../local.env"; do if [ -f "$_e" ]; then set -a; . "$_e"; set +a; break; fi; done
here="$(cd "$(dirname "$0")/.." && pwd)"
LIBP="${1:-${ST_LIB:?give the library folder as first argument, or set ST_LIB}}"
NAME="${2:-SampleTank 2}"
MV="${MPC_VST:?set MPC_VST to your mpc-vst-plugins copy, or create local.env}"
w() { (cd "$1" && pwd -W 2>/dev/null || pwd); }
SRC="src_pub/sp_engine.c src_pub/sp_delta.c src_pub/sp_library.c src_pub/sp_load_sth.c src_pub/sp_load_sti.c src_pub/sp_load_stw.c src_pub/sp_load_stip.c src_pub/sp_dsp.c src_pub/sp_edit.c src_pub/sp_edit_fx.c src_pub/sp_edit_host.c src_pub/sp_fx_chain.c src_pub/sp_voice.c src_pub/sp_psts.c src_pub/sp_fx_am_modulation.c src_pub/sp_fx_auto_pan.c src_pub/sp_fx_distortion.c src_pub/sp_fx_envelope_flanger.c src_pub/sp_fx_flanger.c src_pub/sp_fx_fm_modulation.c src_pub/sp_fx_grp_filt.c src_pub/sp_fx_grp_mod.c src_pub/sp_fx_grp_rev.c src_pub/sp_fx_leslie.c src_pub/sp_fx_limiter.c src_pub/sp_fx_multi_chorus.c src_pub/sp_fx_parameq.c src_pub/sp_fx_phaser.c src_pub/sp_fx_phonograph.c src_pub/sp_fx_preamp.c src_pub/sp_fx_stereo_chorus.c src_pub/sp_fx_stereo_echo.c src_pub/sp_fx_tonecontrol.c src_pub/sp_fx_tremolo.c src_pub/sp_fx_wah.c src_pub/sp_fx_eqcomp.c src_pub/sp_fx_resfilter.c src_pub/sp_fx_lofi.c src_pub/sp_fx_chstrip.c src_pub/sp_fx_multifilter.c src_pub/sp_fx_compressor.c src_pub/sp_fx_overdrive.c src_pub/sp_fx_crusher.c src_pub/sp_fx_slicer.c src_pub/sp_fx_plate_reverb.c src_pub/sp_fx_hall_reverb.c src_pub/sp_fx_room_reverb.c src_pub/sp_fx_cabinet.c src_pub/sp_fx_cabinet_tab.c src_pub/sp_fx_spring.c src_ui/ui_browse.c"
MSYS_NO_PATHCONV=1 docker.exe run --rm -v "$(w "$here"):/w/stmpc" -v "$(w "$MV"):/w/mv:ro" -v "$LIBP:/banks:ro"   -w /w/stmpc gcc:12 /bin/bash -c "
set -e
gcc -std=gnu99 -O1 -g -fsanitize=address,undefined -Wall -Wextra -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 -DMODULE_SUBDIR='\"library\"'   -DHAS_DISPLAY_REV=1 -DPARAM_TEXT_MAX=48 -DHAS_LFO_BPM=1 -DSP_FX_GROUPS=1 -Isrc_pub -Isrc_ui -I/w/mv/wrapper -o /tmp/host_wrapsim tests_pub/host_wrapsim_pub.c   $SRC -lm -lpthread
/tmp/host_wrapsim /tmp/spm /banks
"
