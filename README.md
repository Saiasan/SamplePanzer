# SamplePanzer

SamplePanzer is an instrument plugin for the Akai MPC in standalone mode
(MPC OS 3.10.1 or later). It plays sound libraries in the SampleTank 2 format
(`.sti`, `.sth`, `.stw`, `.stip` files), such as the SampleTank 2 libraries,
Sonic Synth, Miroslav Philharmonik, OmniSynth 2 and others built in that format.

![SamplePanzer HOME page on an MPC, playing the Pan Flute test preset](art/screenshot_home.png)

## No sounds included

This plugin provides no sounds of its own, apart from two test presets. Its only
purpose is to let the legitimate owners of sound libraries in this format use
them on their standalone MPC. You need your own copy of the libraries.

## Test presets

`TestPresets/` holds two presets (`Pipe/Pan Flute`, `Pipe/Piccolo`) converted to
the SampleTank 2 format from the free GeneralUser GS v2.0.3 SoundFont by
S. Christian Collins, under its own license (`TestPresets/LICENSE GeneralUser GS.txt`),
not the GPL. They let you check the plugin without any library: copy the
`TestPresets` folder to a drive the MPC sees, then select it on the SETUP page.

## Disclaimer

This project is independent. It is not affiliated with, endorsed by or
supported by IK Multimedia, nor by any of the authors or publishers of the
libraries named above. SampleTank and all library, instrument and program names
are trademarks or property of their respective owners and are used here only to
describe compatibility.

SamplePanzer is a clean-room reimplementation: the file format and the sound
processing were rebuilt from documentation of observed behaviour and bench
measurements. It contains no code, data or assets belonging to IK Multimedia or
to the library publishers.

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

## License

SamplePanzer is free software, released under the GNU General Public License,
version 3 or (at your option) any later version: see `LICENSE`.
The plugin binaries also include the `mpc-vst-plugins` wrapper (MIT License).
The test presets keep the GeneralUser GS license (see above).
The home picture (`art/home_painted.jpg`) is AI-generated. Fonts: Titillium Web,
SIL Open Font License (`vst_pub/fonts/OFL.txt`).
