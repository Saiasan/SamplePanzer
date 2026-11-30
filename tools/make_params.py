#!/usr/bin/env python3
"""Writes vst/params.json (the MPC parameter list of SamplePanzer).

The order is frozen by vst/params.lock after the first build: only append new
parameters at the END of the list, or saved projects break.
Run from stmpc/:  python tools/make_params.py
"""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "vst", "params.json")

# st_engine.c TYPES: original FX menu order and names, effects ported later appended at the end.
FX_TYPES = ["EMPTY", "Reverb", "Ambience", "Reverb Delay", "Spring Reverb", "Delay", "Filter", "Envelope Filter",
            "Wah-Wah", "Chorus", "Multi Chorus", "Phaser", "AM Modulation", "FM Modulation", "Flanger", "Auto Pan", "Tremolo",
            "Rotary Speaker", "Lo-Fi", "Distortion", "Phonograph", "ToneControl", "Cabinet", "Parametriq EQ",
            "Compressor", "Limiter", "Slicer", "EQ/COMP", "Multi Filter", "Envelope Flanger", "Crusher",
            "Overdrive", "PreAmp", "Channel Strip", "CSReverb"]

# key, name, min, max, extra (st_edit.c st_edit_defs order)
EDITS = [("transpose", "Transpose", -24, 24, {}), ("fine", "Fine Tune", -50, 50, {}),
         ("volume", "Volume", -24, 12, {}), ("pan", "Pan", -64, 63, {}),
         ("cutoff", "Cutoff", -63, 63, {}), ("reso", "Resonance", -63, 63, {}),
         ("ftype", "Filter Type", 0, 3, {"qlink_ticks": 6}), ("slope", "Filter Slope", 0, 3, {"qlink_ticks": 6}),
         ("amp_a", "Amp Attack", -63, 63, {}), ("amp_h", "Amp Hold", -63, 63, {}),
         ("amp_d", "Amp Decay", -63, 63, {}), ("amp_s", "Amp Sustain", -63, 63, {}),
         ("amp_r", "Amp Release", -63, 63, {}),
         ("mod_a", "Mod Attack", -63, 63, {}), ("mod_h", "Mod Hold", -63, 63, {}),
         ("mod_d", "Mod Decay", -63, 63, {}), ("mod_s", "Mod Sustain", -63, 63, {}),
         ("mod_r", "Mod Release", -63, 63, {}),
         ("lfo_shape", "LFO Shape", 0, 5, {"qlink_ticks": 6}), ("lfo_rate", "LFO Rate", -63, 63, {}),
         ("lfo_depth", "LFO Depth", -64, 63, {}), ("lfo_delay", "LFO Delay", -63, 63, {})]


EDITS2 = [("env2_filter", "Env2 Filter", -100, 100, {}), ("env2_pitch", "Env2 Pitch", -240, 240, {}),
          ("vel_amp", "Vel Amp", -60, 60, {}), ("vel_filter", "Vel Filter", -100, 100, {}),
          ("vel_pitch", "Vel Pitch", -240, 240, {}), ("vel_res", "Vel Reso", -100, 100, {}),
          ("vel_lfo", "Vel LFO Depth", -100, 100, {}), ("vel_env2s", "Vel Env2 Sustain", -60, 60, {}),
          ("lfo_level", "LFO1 Level", -60, 60, {}), ("lfo_pitch", "LFO1 Pitch", -240, 240, {}),
          ("lfo_filter", "LFO1 Filter", -100, 100, {}), ("lfo_free", "LFO1 Free Run", 0, 2, {"qlink_ticks": 6}),
          ("lfo2_shape", "LFO2 Shape", 0, 5, {"qlink_ticks": 6}), ("lfo2_rate", "LFO2 Rate", -63, 63, {}),
          ("lfo2_depth", "LFO2 Depth", -100, 100, {}), ("lfo2_level", "LFO2 Level", -60, 60, {}),
          ("lfo2_pitch", "LFO2 Pitch", -240, 240, {}), ("lfo2_filter", "LFO2 Filter", -100, 100, {}),
          ("lfo2_pan", "LFO2 Pan", -60, 60, {}), ("bender", "Bend Range", -24, 24, {}),
          ("part_transp", "Part Transpose", -48, 48, {}), ("key_lo", "Key Low", 0, 127, {}),
          ("key_hi", "Key High", -127, 0, {}), ("vel_lo", "Vel Low", 0, 126, {}), ("vel_hi", "Vel High", -126, 0, {}),
          ("vmode", "Voice Mode", 0, 4, {"qlink_ticks": 6, "options": ["PRESET", "MONO", "LEGATO1", "LEGATO2", "POLY"]}), ("ptime", "Glide Time", -63, 63, {}),
          ("pcurve", "Glide Curve", -90, 200, {})]


def p(key, name, lo=0, hi=1, default=0, **kw):
    d = {"key": key, "name": name, "min": lo, "max": hi, "default": default}
    d.update(kw)
    return d


def momentary(key, name, **kw):
    return p(key, name, momentary=True, **kw)


def text(key, name, **kw):
    d = {"key": key, "name": name, "display": "string"}
    d.update(kw)
    return d


def tsel(key, name):
    return p(key, name, access="write", display="string")


def main():
    L = []
    L.append(p("sound", "Sound", 0, 4095, display="int", dynamic_display=True, refresh_display=True, nudge_pct=2))
    L.append(momentary("sound_prev", "Sound -", refresh_display=True))
    L.append(momentary("sound_next", "Sound +", refresh_display=True))
    L.append(p("cat", "Group", 0, 31, display="int", dynamic_display=True, refresh_display=True, nudge_pct=2))
    L.append(momentary("cat_prev", "Group -", step_of="cat", step_delta=-1, debounce_ms=0))
    L.append(momentary("cat_next", "Group +", step_of="cat", step_delta=1, debounce_ms=0))
    L.append(p("level", "Level", 0, 127, 100, display="int", nudge_pct=2))
    for key, name, lo, hi, extra in EDITS:
        L.append(p(key, name, lo, hi, display="int", dynamic_display=True, nudge_pct=2, **extra))
    L.append(momentary("reset_edits", "Reset Edits", refresh_display=True))
    # browser
    L.append(p("grp", "Browse Group", 0, 127, display="int", dynamic_display=True, refresh_display=True, nudge_pct=2))
    for i in range(1, 17):
        L.append(tsel("grp_tsel_%d" % i, "Browse Group %d" % i))
    L.append(p("bpage", "Browse Page", 0, 127, display="int", dynamic_display=True, refresh_display=True, nudge_pct=2))
    L.append(momentary("bpage_prev", "Page -", refresh_display=True))
    L.append(momentary("bpage_next", "Page +", refresh_display=True))
    for i in range(1, 33):
        L.append(tsel("bp_tsel_%d" % i, "Browse Sound %d" % i))
    L.append(text("binfo", "Browse Info"))
    L.append(text("status", "Status", live=True))
    L.append(text("version", "Version"))
    # effects
    L.append(p("fxs", "FX Slot", 0, 4, display="int", dynamic_display=True, refresh_display=True))
    for i in range(1, 6):
        L.append(tsel("fxs_tsel_%d" % i, "FX Slot %d" % i))
    # whole number named by the engine (fx_type_display), not an option list: the wrapper's settle() sticks
    # on a wheel reversal in a list of more than 25 steps; nudge_pct steps one per move in its own direction
    L.append(p("fx_type", "FX Type", 0, len(FX_TYPES) - 1, refresh_display=True, display="int",
               dynamic_display=True, nudge_pct=2))
    L.append(momentary("fx_type_prev", "FX Type -", step_of="fx_type", step_delta=-1, debounce_ms=0))
    L.append(momentary("fx_type_next", "FX Type +", step_of="fx_type", step_delta=1, debounce_ms=0))
    L.append(p("fx_on", "FX On", 0, 1, 1, refresh_display=True, display="int"))
    L.append(p("fx_ppage", "FX Page", 0, 3, display="int", dynamic_display=True, refresh_display=True))
    L.append(momentary("fx_ppage_prev", "FX Page -", step_of="fx_ppage", step_delta=-1, debounce_ms=0))
    L.append(momentary("fx_ppage_next", "FX Page +", step_of="fx_ppage", step_delta=1, debounce_ms=0))
    for i in range(1, 9):
        L.append(p("fx_p%d" % i, "FX P%d" % i, 0, 127, display="int", dynamic_name=True, dynamic_display=True,
                   nudge_pct=2))
    L.append(text("fx_info", "FX Info"))
    # envelope picture (engine-driven)
    for env in "am":
        for part in "hl":
            for c in range(1, 33):
                # 0.1.2 picture (32 columns), replaced by envw_* in 0.1.3: kept for the saved indices
                L.append(p("envv_%s_%s_%02d" % (env, part, c), "Env %s%s %d" % (env.upper(), part, c), 0, 127,
                           display="int", legacy=True))
    L.append(momentary("rescan", "Rescan Library", refresh_display=True))
    L.append(text("mod_info", "Mod Wheel", live=True))   # 0.1.1: mod wheel monitor (SYNTH page)
    # 0.1.2: modulation amounts, LFO 2, range and voice mode (st_edit.c st_edit_defs order, after lfo_delay)
    for key, name, lo, hi, extra in EDITS2:
        L.append(p(key, name, lo, hi, display="int", dynamic_display=True, nudge_pct=2, **extra))
    # 0.1.3: FX tempo sync (slot mode bit 0)
    L.append(p("fx_sync", "FX BPM Sync", 0, 1, 0, dynamic_display=True, refresh_display=True, display="int"))
    # 0.1.3: MACRO A..D (CC12..15), names and descriptions from the .sth
    for m in "abcd":
        L.append(p("macro_" + m, "Macro " + m.upper(), 0, 127, 64, display="int", dynamic_name=True,
                   dynamic_display=True, nudge_pct=2))
    for m in "abcd":
        L.append(text("macro_d" + m, "Macro %s Info" % m.upper()))
    # 0.1.3: finer envelope picture, 64 columns: top, bottom and stage point (engine-driven)
    for env in "am":
        for part in "hld":
            for c in range(1, 65):
                L.append(p("envw_%s_%s_%02d" % (env, part, c), "Env %s%s %d" % (env.upper(), part, c), 0, 127,
                           display="int", live=True))
    # 0.1.4: group list paging (banks with more than 16 top folders)
    L.append(momentary("gpage_prev", "Group Page -", refresh_display=True))
    L.append(momentary("gpage_next", "Group Page +", refresh_display=True))
    L.append(text("ginfo", "Group Page Info"))
    # 0.1.7: one on/off switch per effect slot, beside the chain list
    for n in range(1, 6):
        L.append(p("fxon_%d" % n, "FX %d On" % n, 0, 1, 1, refresh_display=True, display="int"))
    # 0.1.7: PART SYNC (loop tempo follows the host tempo)
    L.append(p("part_sync", "Part Sync", 0, 1, 0, refresh_display=True, display="int"))
    L.append(text("sync_info", "Sync Info"))
    # 0.1.10: SYNTH engine (manual SYNTH: RESAMP, PS/TS, STRETCH), PRESET = the preset's own
    L.append(p("syn_eng", "Synth Engine", 0, 3, 0, refresh_display=True, display="int", qlink_ticks=6,
               options=["PRESET", "RESAMP", "PS/TS", "STRETCH"]))
    # 0.1.11: SETUP page, library folder chooser (8 rows, Q-Link 1 = highlight)
    L.append(text("lib_path", "Library Folder"))
    L.append(text("lib_bdir", "Browsed Folder"))
    L.append(text("lib_target", "Use Target"))
    L.append(p("lib_dpage", "Folder Page", 0, 31, 0, display="int", dynamic_display=True, refresh_display=True))
    for n in range(1, 9):
        L.append(p("lib_dsel_%d" % n, "Folder %d" % n, access="write", display="string"))
    L.append(p("lib_dcur", "Folder Cursor", 0, 255, 0, display="int", refresh_display=True, nudge_pct=10))
    for key, name in (("lib_open", "Open Folder"), ("lib_use", "Use Folder"), ("lib_drives", "Drives"),
                      ("lib_home", "Library Home"), ("lib_pgup", "Folder Page -"), ("lib_pgdn", "Folder Page +")):
        L.append(momentary(key, name, refresh_display=True))
    # 0.1.12: library column of the browser ("<library>/<group>/<sound>" folders)
    L.append(p("bank", "Browse Library", 0, 63, display="int", dynamic_display=True, refresh_display=True,
               nudge_pct=2))
    for i in range(1, 17):
        L.append(tsel("bank_tsel_%d" % i, "Browse Library %d" % i))
    L.append(momentary("bkpage_prev", "Library Page -", refresh_display=True))
    L.append(momentary("bkpage_next", "Library Page +", refresh_display=True))
    L.append(text("bkinfo", "Library Page Info"))
    # 0.1.16: LFO 1 / LFO 2 BPM SYNC (rate knob = division, rate from the host tempo)
    L.append(p("lfo_sync", "LFO1 BPM Sync", 0, 1, 0, display="int", dynamic_display=True, refresh_display=True))
    L.append(p("lfo2_sync", "LFO2 BPM Sync", 0, 1, 0, display="int", dynamic_display=True, refresh_display=True))
    # 0.1.17: VELOCITY CURVE (manual 7.9), default NORMAL = velocity unchanged
    L.append(p("vel_curve", "Velocity Curve", 0, 5, 2, display="int", dynamic_display=True, refresh_display=True,
               qlink_ticks=6, options=["COMP2", "COMP1", "NORMAL", "EXP1", "EXP2", "FLAT"]))
    # 0.1.23: BPM SYNC per FX slot (fx_sync stays: the slot shown on the FX page)
    for n in range(1, 6):
        L.append(p("fxsync_%d" % n, "FX %d BPM Sync" % n, 0, 1, 0, refresh_display=True, display="int"))
    # 0.2.0: global FX switches (bottom of the FX page): master bypass, BPM SYNC of every slot
    L.append(p("fx_gon", "FX On (all)", 0, 1, 1, refresh_display=True, display="int"))
    L.append(p("fx_gsync", "FX BPM Sync (all)", 0, 1, 0, refresh_display=True, display="int"))
    keys = [q["key"] for q in L]
    assert len(keys) == len(set(keys))
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write('{\n  "name": "SamplePanzer",\n  "params": [\n')
        f.write(",\n".join("    " + json.dumps(q) for q in L))
        f.write("\n  ]\n}\n")
    print("wrote %d params" % len(L))


if __name__ == "__main__":
    main()
