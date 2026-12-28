#!/usr/bin/env bash
# Official MPC folder ("VST2 Plugins", MPC OS 3.10.1+) for SamplePanzer, 32 and 64 bits merged.
# Output in dist_pub/.
# No sound data is packed: users point the SETUP page at their own library.
# Packaging uses MPC_VST_RELEASE (a copy of the current mpc-vst-plugins main) when set, so the
# installers match the catalog template; the build itself keeps MPC_VST.
# Run from stmpc/ after ./build.sh:  bash tools/release_public.sh 0.1.0
set -euo pipefail
for _e in "$(dirname "$0")/local.env" "$(dirname "$0")/../local.env"; do if [ -f "$_e" ]; then set -a; . "$_e"; set +a; break; fi; done
V="$1"
MV="${MPC_VST:?set MPC_VST to your mpc-vst-plugins copy, or create local.env}"; SDK="${MPC_SDK:?set MPC_SDK to your mpc-plugin-builder-sdk copy, or create local.env}"
B="vst_pub/build"
SK="$B/skin/local - VST - SamplePanzer"
AB="Sample player for SampleTank 2.x and 3 sound files from your own installation, SoundFont 2 (.sf2) and SFZ. Not affiliated with IK Multimedia; trademarks belong to their owners."
RQ="Your own sound libraries: SampleTank 2 (.sti/.sth/.stw/.stip), SampleTank 3 (.st3i/.pak and your own .vpa), .sf2 or .sfz, chosen on the SETUP page"
MVR="${MPC_VST_RELEASE:-$MV}"
CAT=(--id samplepanzer --repo "${SP_REPO:?set SP_REPO=owner/name of your public repo in local.env}" --license GPL-3.0-or-later --extra "LICENSE:LICENSE" --extra "NOTICE:NOTICE")
[ -f LICENSE ] || { echo "LICENSE (GPL v3 text) missing in $(pwd)" >&2; exit 1; }
python tools/check_pub_clean.py
# refuse a stale build: both binaries and the skin must be newer than every public source
for f in "$B/samplepanzer.so" "$B/aarch64/samplepanzer.so" "$SK/Plugin Skins/TUI.json"; do
  [ -f "$f" ] || { echo "missing $f: run ./build.sh" >&2; exit 1; }
  n=$(find src_pub src_ui src_fmt vst_pub/layout.conf vst_pub/params.json vst_pub/vst.json -newer "$f" -type f | head -1)
  [ -z "$n" ] || { echo "$f is older than $n: run ./build.sh" >&2; exit 1; }
done
for f in params.json layout.conf; do
  [ ! -f vst/$f ] || cmp -s vst/$f vst_pub/$f || { echo "vst_pub/$f differs from vst/$f: copy it and rebuild" >&2; exit 1; }
done
python "$(dirname "$0")/skin_focus_fix.py" "$SK" vst_pub/params.json
# Sounds mode tile and TRACK EDIT icon (tools/make_browser_images.py)
mkdir -p "$SK/Plugin Skins/browser_images"
cp art/browser/soundsmode.png art/browser/trackedit.png "$SK/Plugin Skins/browser_images/"
rm -rf dist_pub; mkdir -p dist_pub/aarch64
python "$MVR/tools/release.py" --so "$B/samplepanzer.so" --skin "$SK" --entry "$B/pluginlist-entry.xml" --version "$V" --about "$AB" --requires "$RQ" "${CAT[@]}" -o dist_pub
python "$MVR/tools/release.py" --so "$B/aarch64/samplepanzer.so" --skin "$SK" --entry "$B/pluginlist-entry.xml" --version "$V" --about "$AB" --requires "$RQ" "${CAT[@]}" -o dist_pub/aarch64
python "$SDK/tools/legacy_convert.py" dist_pub/*-mpc-armv7.zip dist_pub/aarch64/*-mpc-aarch64.zip --out dist_pub/official --zip
python tools/official_fix.py dist_pub/official
python "$SDK/tools/validate.py" "$(ls -d dist_pub/official/*/ | head -1)"
# catalog name for the Akai one-folder zip (open-mpc lists it under "MPC OS 3.10.1 or later")
for z in dist_pub/official/*.zip; do [ "$z" = "dist_pub/official/SamplePanzer-$V-mpc-sdk.zip" ] || mv "$z" "dist_pub/official/SamplePanzer-$V-mpc-sdk.zip"; done
