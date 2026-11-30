#!/usr/bin/env bash
# Renders only the skin (params.h + Plugin Skins) in the html-art container: no compile.
# Same command as build_port.sh step 2 (same -u: a root-made skin folder breaks the next build.sh). Run from stmpc/:  bash tools/skin_only.sh
set -euo pipefail
for _e in "$(dirname "$0")/local.env" "$(dirname "$0")/../local.env"; do if [ -f "$_e" ]; then set -a; . "$_e"; set +a; break; fi; done
here="$(cd "$(dirname "$0")/.." && pwd)"
MV="${MPC_VST:?set MPC_VST to your mpc-vst-plugins copy, or create local.env}"
w() { local p; p="$(cd "$1" && pwd -W 2>/dev/null || pwd)"; echo "$p"; }
ROOT="$(w "$here")"
MVW="$(w "$MV")"
MSYS_NO_PATHCONV=1 docker.exe build -q -t mpc-vst-html-art "$MVW/tools/html_art" >/dev/null
MSYS_NO_PATHCONV=1 docker.exe run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/w" -v "$MVW:/mv:ro" \
  -e SHADOW_TITLE_FONT=/w/vst/fonts/TitilliumWeb-SemiBold.ttf -w /w mpc-vst-html-art \
  python3 /mv/tools/gen_vst.py vst/vst.json
