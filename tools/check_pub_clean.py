#!/usr/bin/env python3
"""Clean-room audit of the public edition. Exit code 1 on any finding.

Scans src_pub/, vst_pub/ (text files) and the public tools for: addresses of
the original program image (0x10xxxxxx), includes or paths reaching src/ or
handoff/notes/, original class names, and trademarked effect names (D6 allows SampleTank/IK
only as a compatibility statement and disclaimer).
Run from stmpc/:  python tools/check_pub_clean.py
"""
import os
import codecs
import re
import sys


def _r(t):
    """Names kept rot13-encoded so that this file does not contain them."""
    return codecs.decode(t, "rot13")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
SCAN = ["src_pub", "vst_pub", "src_ui", "tests_pub"]
TOOLS = ["sync_pub_ui.py", "release_public.sh", "official_fix.py", "check_pub_clean.py", "test_port_pub.sh",
         "make_art.py", "make_home.py", "make_layout.py", "make_params.py", "skin_only.sh", "export_public.py", "skin_focus_fix.py"]
TEXT = (".c", ".h", ".json", ".conf", ".css", ".py", ".sh", ".md", ".txt")
RULES = [
    ("image address", re.compile(r"0x10[0-9a-fA-F]{6}\b")),
    ("internal source", re.compile(r"(\.\./src/|\"src/|\binternal/|handoff/notes|ghidra_out|x87rt)")),
    ("original class name", re.compile(r"\b(TSamplerEngine|CPolyInterpolator|CRA[A-Za-z]*PSTS|TChannelEffect\w*|vpa::)\b")),
    ("trademark", re.compile("(" + _r("Nzcyvghor|NzcyvGhor|Ivavylmre|FgbzcBQ") + ")")),   # D6: IK named only in the disclaimer
    ("personal path", re.compile("(" + _r("/u/ERN") + r"|(?<![\w$])[A-Za-z]:[/\\](" + _r("ERN|Onaxf|Fzcygaxpbai")
                                 + ")|" + _r("/u/Fzcygaxpbai|Fnvnfna") + ")", re.I)),
]
ALLOW = {"check_pub_clean.py"}   # this file names the patterns it looks for


def files():
    for d in SCAN:
        for base, dirs, names in os.walk(os.path.join(ROOT, d)):
            dirs[:] = [x for x in dirs if x != "build"]
            for n in names:
                if n.endswith(TEXT):
                    yield os.path.join(base, n)
    for t in TOOLS:
        p = os.path.join(ROOT, "tools", t)
        if os.path.exists(p):
            yield p


bad = 0
for path in files():
    if os.path.basename(path) in ALLOW:
        continue
    with open(path, encoding="utf-8", errors="replace") as f:
        for no, line in enumerate(f, 1):
            for what, rx in RULES:
                if rx.search(line):
                    bad += 1
                    print("%s:%d: %s: %s" % (os.path.relpath(path, ROOT), no, what, line.strip()[:100]))
print("check_pub_clean: %d finding(s)" % bad)
sys.exit(1 if bad else 0)
