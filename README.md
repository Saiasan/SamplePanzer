# SamplePanzer

A sample-playback instrument plugin for the Akai MPC (standalone, MPC OS 3.10.1+),
written from scratch. It plays the SampleTank 2 library that you own: no sound,
preset or sample is included in this repository or in its releases.

## Install on the MPC

1. Copy the folder `local - VST - SamplePanzer` from the release zip into
   `VST2 Plugins` at the root of a drive the MPC sees.
2. On the MPC: Preferences > Enhancements (Beta) > Enable Enhancements and
   External Plugin Support.
3. Load SamplePanzer as a plugin instrument, then pick your library folder on the
   SETUP page.

## Build

Docker (gcc:12) and a copy of `mpc-vst-plugins` are required; copy
`local.env.example` to `local.env` and set the paths, then:

    BUILD_EDITION=public ./build.sh
    bash tools/release_public.sh <version>

`bash tools/test_port_pub.sh` runs the off-device tests.

The home picture (`art/home_painted.jpg`) is AI-generated. Fonts: Titillium Web,
SIL Open Font License (`vst_pub/fonts/OFL.txt`).
