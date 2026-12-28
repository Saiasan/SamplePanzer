"""Let the data wheel scroll the effect type from the FX slot rows.

Run on a built skin folder:
    python tools/skin_focus_fix.py "<skin dir>" <params.json>
(the folder that holds "Plugin Skins/TUI.json"); the release scripts do it.

shadow_skin.py binds a list row's "Data" handle to its 0/1 slot selector. The
wrapper drops a wheel click on such a row (it reads back the same on/off state),
so after a tap on a slot the wheel did nothing (0.1.26); making the rows
unfocusable (0.1.27) left no focus at all after the tap.

Since 0.2.0 the FX slot rows use a copy of their row definition where the tap
(actions), the tile and the text read a second, named handle "Sel" (the slot
selector), as shadow_skin.py's popup wheel=1 does with "Open". "Data", the
handle the data wheel and the Q-Link nudge, is the effect type. Every row takes
the hardware focus, so a tap selects the slot and gives the wheel the type.

0.3.4: also sets the Q-Link outline of the SAVE page. shadow_skin.py keeps 26 px
above a field for a label; these fields have theirs on the left. The outline is
closer above, and starts further left so that its Q mark stays off the type.
"""
import copy
import json
import os
import sys

ROWS = "fxs_tsel "    # componentData names "<list key> <row>"
WHEEL_KEY = "fx_type"  # parameter the wheel edits on those rows
SUFFIX = "_wheel"
OUTLINE = {"SAVE": "248 92 748 112"}   # tab: x y w h in the plugin area


def walk(o):
    if isinstance(o, dict):
        cd = o.get("componentData")
        if isinstance(cd, dict) and isinstance(o.get("bounds"), dict):
            yield o
        for v in o.values():
            yield from walk(v)
    elif isinstance(o, list):
        for v in o:
            yield from walk(v)


def pages(o):
    if isinstance(o, dict):
        if "tabName" in o and "qlinkBoundsData" in o:
            yield o
        for v in o.values():
            yield from pages(v)
    elif isinstance(o, list):
        for v in o:
            yield from pages(v)


def to_sel(o):
    """Every handleName "Data" of a row definition -> "Sel"."""
    if isinstance(o, dict):
        for k, v in o.items():
            if k == "handleName" and v == "Data":
                o[k] = "Sel"
            else:
                to_sel(v)
    elif isinstance(o, list):
        for v in o:
            to_sel(v)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: python tools/skin_focus_fix.py <skin dir> <params.json>")
    path = os.path.join(sys.argv[1], "Plugin Skins", "TUI.json")
    with open(sys.argv[2], encoding="utf-8") as f:
        p = json.load(f)
    keys = [x["key"] for x in (p["params"] if isinstance(p, dict) else p)]
    wheel = "Parameter %d" % keys.index(WHEEL_KEY)
    with open(path, encoding="utf-8") as f:
        tui = json.load(f)
    defs = tui["pageData"]["componentDefinitions"]["localComponentDefinitions"]
    by_key = {d["key"]: d for d in defs}
    n = 0
    for c in walk(tui):
        cd = c["componentData"]
        if not cd.get("name", "").startswith(ROWS):
            continue
        t = cd["type"]
        if not t.endswith(SUFFIX):
            nt = t + SUFFIX
            if nt not in by_key:
                d = copy.deepcopy(by_key[t])
                d["key"] = nt
                to_sel(d["value"])
                defs.append(d)
                by_key[nt] = d
            cd["type"] = nt
            m = c["handle remapping"]["map"]
            sel = [x["value"] for x in m if x["key"] == "Data"][0]
            c["handle remapping"]["map"] = [{"key": "Data", "value": wheel}, {"key": "Sel", "value": sel}]
        c["bounds"]["acceptsHWFocus"] = "Yes"
        n += 1
    m = 0
    for c in pages(tui):
        if c["tabName"] in OUTLINE and c["qlinkBoundsData"] != ["0 0 0 0"]:
            c["qlinkBoundsData"] = [OUTLINE[c["tabName"]]]
            m += 1
    if m != len(OUTLINE):
        sys.exit("skin_focus_fix: %d page outline(s) set, %d expected" % (m, len(OUTLINE)))
    if n or m:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(tui, f, indent=4)   # as shadow_skin.py writes it
    print("skin_focus_fix: %d slot row(s): wheel -> %s (%s), tap -> Sel" % (n, WHEEL_KEY, wheel))


if __name__ == "__main__":
    main()
