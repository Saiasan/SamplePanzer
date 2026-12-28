# SamplePanzer

SamplePanzer is an instrument plugin for the Akai MPC in standalone mode
(MPC OS 3.10.1 or later). It plays sound libraries in the SampleTank 2 format
(`.sti`, `.sth`, `.stw`, `.stip` files), such as the SampleTank 2 libraries,
Sonic Synth, Miroslav Philharmonik, OmniSynth 2 and others built in that format.
It also plays:

- SampleTank 3 instruments (`.st3i` with their `.pak` samples), with two files of
  your own SampleTank 3 installation: see "SampleTank 3 files" below.
- SoundFont 2 (`.sf2`) and SFZ (`.sfz`) files.

![SamplePanzer HOME page on an MPC](art/screenshot_home.png)

## Screenshots

| | |
|---|---|
| ![SYNTH page](art/screenshot_synth.png)<br>SYNTH: pitch, filter, voice mode and glide | ![MACRO page](art/screenshot_macro.png)<br>MACRO: the eight macros of a sound, with what they do |
| ![ENVELOPES page](art/screenshot_envelopes.png)<br>ENVELOPES: amplitude and modulation | ![FX page](art/screenshot_fx.png)<br>FX: five effects in a chain |
| ![LFO page](art/screenshot_lfo.png)<br>LFO: two LFOs and what they move | ![VELOCITY page](art/screenshot_velocity.png)<br>VELOCITY: velocity amounts, key and velocity ranges |
| ![SAVE page](art/screenshot_save.png)<br>SAVE: your own presets, typed on the touch screen | ![BROWSE page](art/screenshot_browse.png)<br>BROWSE: your libraries, their groups and sounds |

## No sounds included

This plugin provides no sounds of its own, apart from two test presets. Its only
purpose is to let the legitimate owners of sound libraries in this format use
them on their standalone MPC. You need your own copy of the libraries.

## SampleTank 3 files

SampleTank 3 sounds and effects need two files that are part of SampleTank 3. They
are not included here: copy them from your own installation into your library
folder, side by side.

| File | Needed for |
|---|---|
| `SampleTank 3.vpa` | every `.st3i` instrument, and the effects Black 76, White 2A, Model 670, Tape Echo, Small Phazer, Uni-V, Opto Tremolo, Rotary, ConvoRoom, Acoustic Resonance, and the amps |
| `SampleTank 3.app.pak` | ConvoRoom, Acoustic Resonance and Rotary |

- The third file of the installation, `SampleTank 3.pak`, is not needed: it only holds
  the pictures of the program.
- These effects work on any sound, SampleTank 2, SoundFont and SFZ included. The other
  SampleTank 3 effects need no file.
- Checked with SampleTank 3.3, 3.5.1, 3.6.5, 3.6.6, 3.7.1, 3.7.2 and 3.7.3. The `.app.pak`
  of 3.3 and 3.5.1 lacks four rooms of ConvoRoom (Church, Concert Hall, Studio, Theater)
  and three choices of Acoustic Resonance (Art Deco, Brandenburg, Philharmonik): use the
  one of 3.6.5 or later to have them all.

One SampleTank 2 effect, CSReverb, is not available: a preset that
uses it plays without it.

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

## Purpose and origin

No version of SampleTank exists for the standalone MPC. SamplePanzer was written for
interoperability, so that people who own these libraries can play them there. Please
use it only with a copy of SampleTank and with libraries that you own.

It is an independent reimplementation, written after studying the original program and
its file formats. It contains no program code, key, sample, preset or graphics from IK
Multimedia or from the library publishers. SampleTank 3 files are read with your own copy
of SampleTank 3, and no decrypted file is written.

## Install on the MPC

1. Copy the folder `local - VST - SamplePanzer` from the release zip into
   `VST2 Plugins` at the root of a drive the MPC sees.
2. On the MPC: Preferences > Enhancements (Beta) > Enable Enhancements and
   External Plugin Support.
3. Load SamplePanzer as a plugin instrument, then pick your library folder on the
   SETUP page.


## Build

Docker, Git and Python are required. Get
[mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) at the commit used
here, with unchanged line endings (needed on Windows), and add the few options the
pages use:

    git clone -c core.autocrlf=false https://github.com/open-mpc/mpc-vst-plugins.git
    cd mpc-vst-plugins
    git checkout d0c8af4
    git apply /path/to/SamplePanzer/tools/mpc-vst-plugins.patch

Copy `local.env.example` to `local.env` and set the paths, then:

    ./build.sh
    bash tools/release_public.sh <version>

`bash tools/test_port_pub.sh` runs the off-device tests. Run without a sound
library, four checks on the `sound` list fail.

## License

SamplePanzer is free software, released under the GNU General Public License,
version 3 or (at your option) any later version: see `LICENSE`.
The plugin binaries also include the `mpc-vst-plugins` wrapper (MIT License, see
`NOTICE`).
The test presets keep the GeneralUser GS license (see above).
The home picture (`art/home_painted.jpg`) is AI-generated. Fonts: Titillium Web,
SIL Open Font License (`vst_pub/fonts/OFL.txt`).
