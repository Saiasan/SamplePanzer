#!/usr/bin/env bash
# Runs mpc-vst-plugins tools/test_port.sh from Git Bash on Windows: the whole script runs inside the gcc:12
# image (Linux gcc with ASan/UBSan and python3), so it never meets the Windows gcc or H:\ paths.
# Public edition (vst_pub/vst.json). Run from stmpc/:  bash tools/test_port_pub.sh
set -euo pipefail
for _e in "$(dirname "$0")/local.env" "$(dirname "$0")/../local.env"; do if [ -f "$_e" ]; then set -a; . "$_e"; set +a; break; fi; done
here="$(cd "$(dirname "$0")/.." && pwd)"
MV="${MPC_VST:?set MPC_VST to your mpc-vst-plugins copy, or create local.env}"
w() { (cd "$1" && pwd -W 2>/dev/null || pwd); }
MSYS_NO_PATHCONV=1 docker.exe run --rm -v "$(w "$here"):/w/stmpc" -v "$(w "$MV"):/w/mv:ro" -w /w/stmpc gcc:12 \
  bash /w/mv/tools/test_port.sh vst_pub/vst.json "$@"
