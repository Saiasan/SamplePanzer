#!/usr/bin/env bash
# Builds the MPC plugin (armv7 + aarch64, skin, pluginList entry) with the mpc-vst-plugins tools.
#   ./build.sh [all|...]  from Git Bash on Windows (Docker Desktop) or from Linux/WSL
# Needs a copy of https://github.com/sd88me/mpc-vst-plugins (MIT, see NOTICE) next to this folder
# (../mpc-vst-plugins) or in MPC_VST.
# Under Git Bash, /c/... paths given to `docker -v` are converted to C:/... for Docker Desktop.
set -euo pipefail
for _e in "$(dirname "$0")/local.env" "$(dirname "$0")/../local.env"; do if [ -f "$_e" ]; then set -a; . "$_e"; set +a; break; fi; done
here="$(cd "$(dirname "$0")" && pwd)"
MPC_VST="${MPC_VST:?set MPC_VST to your mpc-vst-plugins copy, or create local.env}"
[ -x "$MPC_VST/tools/build_port.sh" ] || [ -f "$MPC_VST/tools/build_port.sh" ] || { echo "mpc-vst-plugins not found (set MPC_VST)" >&2; exit 1; }

case "$(uname -s)" in
  MINGW*|MSYS*)
    docker() {
      local a out=()
      for a in "$@"; do
        # only the host side of a mount "-v /c/x:/in/the/container[:ro]"
        if [[ "$a" =~ ^/([a-zA-Z])/([^:]*):(/.*)$ ]]; then a="${BASH_REMATCH[1]}:/${BASH_REMATCH[2]}:${BASH_REMATCH[3]}"; fi
        # and a bare host path (context of "docker build", e.g. tools/html_art)
        if [[ "$a" =~ ^/([a-zA-Z])/([^:]*)$ && -e "$a" ]]; then a="${BASH_REMATCH[1]}:/${BASH_REMATCH[2]}"; fi
        out+=("$a")
      done
      MSYS_NO_PATHCONV=1 docker.exe "${out[@]}"
    }
    export -f docker
    python3() { python "$@"; }   # on Windows, python3 is often the Microsoft Store shortcut
    export -f python3
    ;;
esac
export SHADOW_SKIN_MPC_OS="${SHADOW_SKIN_MPC_OS:-2}"   # skin in MPC OS 2.x format, also read by 3.x
# BUILD_EDITION=public builds the clean-room edition (vst_pub/, sources src_pub/ only).
case "${BUILD_EDITION:-internal}" in
  internal) cfg="$here/vst/vst.json" ;;
  public) cfg="$here/vst_pub/vst.json" ;;
  *) echo "BUILD_EDITION must be internal or public" >&2; exit 1 ;;
esac
exec bash "$MPC_VST/tools/build_port.sh" "$cfg" "${1:-all}"
