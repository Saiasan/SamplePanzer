"""Copy the clean-room edition into the folder of the public repository.

Run from stmpc/:  python tools/export_public.py <public repo folder>

Only the whitelist below is copied (src_pub, src_ui, tests_pub, vst_pub sources,
the shared build script, the public tools and the AI-generated home picture).
Nothing from src/, tests/, docs/, presets, banks or renders. The target gets
its own .gitignore, then check_pub_clean.py is run on it.
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIRS = ["src_pub", "src_ui", "tests_pub", "vst_pub"]
SKIP_DIRS = {"build", "tmp", "__pycache__"}
SKIP_EXT = {".f32", ".wav", ".npy", ".npz", ".pkl", ".log", ".o", ".so", ".zip",
            ".sth", ".sti", ".stw", ".sts", ".stp", ".st2"}
FILES = ["build.sh", "local.env.example", "art/home_painted.jpg",
         "tools/check_pub_clean.py", "tools/release_public.sh", "tools/test_port_pub.sh",
         "tools/sync_pub_ui.py", "tools/official_fix.py", "tools/make_art.py",
         "tools/make_home.py", "tools/make_layout.py", "tools/make_params.py",
         "tools/skin_only.sh", "tools/export_public.py", "tools/skin_focus_fix.py"]
GITIGNORE = """local.env
*.log
build/
vst_pub/build/
dist_pub/
tests_pub/tmp/
*.f32
*.wav
*.npy
*.npz
*.pkl
*.sth
*.sti
*.stw
*.sts
*.stp
*.st2
*.zip
*.so
*.o
__pycache__/
# free test presets shipped with the plugin (GeneralUser GS licence)
!TestPresets/**
"""


def copy(rel, dst):
    out = os.path.join(dst, rel)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    shutil.copy2(os.path.join(HERE, rel), out)


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: python tools/export_public.py <public repo folder>")
    dst = os.path.abspath(sys.argv[1])
    if (os.path.splitdrive(dst)[0].lower() == os.path.splitdrive(HERE)[0].lower()
            and os.path.commonpath([dst, HERE]) == HERE):
        sys.exit("target must be outside this folder")
    n = 0
    for d in DIRS:
        for root, dirs, files in os.walk(os.path.join(HERE, d)):
            dirs[:] = [x for x in dirs if x not in SKIP_DIRS]
            for f in files:
                if os.path.splitext(f)[1].lower() in SKIP_EXT:
                    continue
                copy(os.path.relpath(os.path.join(root, f), HERE), dst)
                n += 1
    for f in FILES:
        copy(f, dst)
        n += 1
    with open(os.path.join(dst, ".gitignore"), "w", newline="\n") as fh:
        fh.write(GITIGNORE)
    print("export_public: %d files -> %s" % (n, dst))
    sys.exit(subprocess.call([sys.executable, "tools/check_pub_clean.py"], cwd=dst))


if __name__ == "__main__":
    main()
