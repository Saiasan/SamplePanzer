#!/usr/bin/env python3
"""HOME page art from the painted picture art/home_painted.jpg (2000 x 1116).

Writes vst/images/home_bg.png (1280 x 628, layout y 86..714) and one turning
knob image per road wheel, vst/images/home_k1..7.png: the wheel's own painted
face cut out of the background, so the painted wheel itself turns.
Geometry (KNOBS, to_layout) is shared with tools/make_layout.py.
Run from stmpc/:  python tools/make_home.py
"""
import os

from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "art", "home_painted.jpg")
OUT = os.path.join(HERE, "..", "vst", "images")

W, H, Y_OFF = 1280, 628, 86
CROP = (0, 76, 2000, 1078)            # keeps the title top (y 81) and the track bottom (y 1077)
SX = W / (CROP[2] - CROP[0])
SY = H / (CROP[3] - CROP[1])
SS = 2                                # knob images at twice the layout resolution

# knobs: source centre x, y, radius of the turning part, mode
#   "face"    the painted face turns (road wheels with their own red index)
#   "face+ix" the painted face turns and gets a red index (the spoked sprocket)
#   "index"   only a light index turns over the still picture (the glossy star badge)
# Wheel centres: least-squares circle fit of each painted knob's rim (largest bright->dark radial step);
# an off-centre crop makes the turning face wobble (the front wheel was 3 px off).
KNOBS = [
    (223.4, 828.9, 77, "face"),         # sprocket (red rim fit; was 8 px off), repainted as a road wheel: r <= 59 px
    (476.4, 932.7, 71, "face"),         # painted rim radius 69.5
    (745.7, 932.5, 71, "face"),
    (1014.4, 932.7, 71, "face"),
    (1278.4, 932.7, 71, "face"),
    (1543.7, 932.7, 71, "face"),
    (1789.6, 824.2, 64, "face"),        # rim 62.3: repainted below with a scaled copy of a lower wheel
    (1800, 148, 52, "index"),
]

# The sprocket (spoked) and the front wheel (no red scale ring) differ from the five lower wheels: paste a
# scaled copy of lower wheel 4 (radius COPY_R around its centre) over each so all seven wheels look alike.
# REPAINT: target centre x, y, pasted radius (source pixels); face rim = 69.5 * pasted / COPY_R.
COPY_FROM, COPY_R = (1014.4, 932.7), 104
REPAINT = [(223.4, 828.9, 112), (1789.6, 824.2, 104 * 62.3 / 69.5)]


def to_layout(x, y):
    """Source picture pixel -> layout pixel."""
    return (x - CROP[0]) * SX, Y_OFF + (y - CROP[1]) * SY


def knob_geometry():
    """[(cx, cy, r)] in layout pixels; r is the knob radius (image box = 2r + 8)."""
    out = []
    for x, y, rad, _mode in KNOBS:
        cx, cy = to_layout(x, y)
        out.append((round(cx), round(cy), round(rad * SX)))
    return out


def repaint_wheels(pic):
    """Paste lower wheel COPY_FROM, scaled, over each REPAINT wheel (source pixels)."""
    (fx, fy), R = COPY_FROM, COPY_R
    disc0 = pic.copy()
    for tx, ty, out in REPAINT:
        n = round(2 * out)
        disc = disc0.transform((n, n), Image.EXTENT, (fx - R, fy - R, fx + R, fy + R), Image.BICUBIC)
        m = Image.new("L", (n, n), 0)
        ImageDraw.Draw(m).ellipse((2, 2, n - 2, n - 2), fill=255)
        pic.paste(disc, (round(tx - n / 2), round(ty - n / 2)), m.filter(ImageFilter.GaussianBlur(1.5)))
    return pic


def main():
    full = repaint_wheels(Image.open(SRC).convert("RGB"))
    src = full.crop(CROP)
    bg = src.resize((W, H), Image.LANCZOS)
    os.makedirs(OUT, exist_ok=True)
    bg.save(os.path.join(OUT, "home_bg.png"), optimize=True)
    print("wrote home_bg.png")
    for i, ((x, y, rad, mode), (cx, cy, r)) in enumerate(zip(KNOBS, knob_geometry()), 1):
        # the builder draws the image in a (2r + 8) square centred on the knob; the crop is centred on the exact
        # (sub-pixel) painted centre so the face turns about its own axis
        half = (r + 4) * SS
        n = 2 * half
        hx, hy = (r + 4) / SX, (r + 4) / SY                # half box in source pixels
        face = full.transform((n, n), Image.EXTENT, (x - hx, y - hy, x + hx, y + hy), Image.BICUBIC).convert("RGBA")
        fx, fy = rad * SX * SS, rad * SY * SS          # face radii in this image
        if mode == "index":
            face = Image.new("RGBA", face.size, (0, 0, 0, 0))
            d = ImageDraw.Draw(face)
            w = 3 * SS
            d.rounded_rectangle((n / 2 - w, n / 2 - fy + 4 * SS, n / 2 + w, n / 2 - fy * 0.45),
                                radius=w, fill=(255, 240, 236, 255), outline=(90, 8, 10, 255), width=SS)
        if mode == "face+ix":
            d = ImageDraw.Draw(face)
            w = 3.5 * SS
            d.rounded_rectangle((n / 2 - w, n / 2 - fy + 6 * SS, n / 2 + w, n / 2 - fy * 0.42),
                                radius=w, fill=(222, 30, 38, 255), outline=(60, 6, 8, 255), width=SS)
        # anti-aliased elliptic mask (4x then down)
        m = Image.new("L", (n * 4, n * 4), 0)
        ImageDraw.Draw(m).ellipse((2 * n - 4 * fx, 2 * n - 4 * fy, 2 * n + 4 * fx, 2 * n + 4 * fy), fill=255)
        if mode != "index":                             # the index image is already transparent around it
            face.putalpha(m.resize((n, n), Image.LANCZOS))
        name = "home_k%d.png" % i
        face.save(os.path.join(OUT, name), optimize=True)
        print("wrote", name, "at", cx, cy, "r", r)


if __name__ == "__main__":
    main()
