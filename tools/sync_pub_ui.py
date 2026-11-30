#!/usr/bin/env python3
"""Copies the UI files shared by both editions from vst/ to vst_pub/.

params.json, params.lock, layout.conf, skin.css, images/ and fonts/ hold no
data derived from the original program (generic names, the user's own
painting, an OFL font), so the public edition reuses them unchanged.
Run from stmpc/ after any UI change:  python tools/sync_pub_ui.py
"""
import os
import shutil

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "vst")
DST = os.path.join(HERE, "..", "vst_pub")
FILES = ["params.json", "params.lock", "layout.conf", "skin.css"]
DIRS = ["images", "fonts"]

for f in FILES:
    shutil.copy2(os.path.join(SRC, f), os.path.join(DST, f))
for d in DIRS:
    shutil.rmtree(os.path.join(DST, d), ignore_errors=True)
    shutil.copytree(os.path.join(SRC, d), os.path.join(DST, d))
print("vst_pub: %d files + %s synced" % (len(FILES), ", ".join(DIRS)))
