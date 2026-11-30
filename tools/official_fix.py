"""After legacy_convert.py: declare the scripted UI version the skin needs (SDK validate.py), in the folder and the zip."""
import os, sys, zipfile
out = sys.argv[1]
folder = next(d for d in os.listdir(out) if os.path.isdir(os.path.join(out, d)))
vx = os.path.join(out, folder, "version.xml")
s = open(vx, encoding="utf-8").read()
if "<uiversion>" not in s:
    s = s.replace("</plugincontent>", "\t<uiversion>0.1.0.0</uiversion>\n</plugincontent>")
    open(vx, "w", encoding="utf-8", newline="\n").write(s)
for z in [f for f in os.listdir(out) if f.endswith(".zip")]:
    src = os.path.join(out, z); tmp = src + ".tmp"
    with zipfile.ZipFile(src) as a, zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as b:
        for i in a.infolist():
            b.writestr(i, s.encode() if i.filename == folder + "/version.xml" else a.read(i))
    os.replace(tmp, src)
print("uiversion ok:", folder)
