#!/usr/bin/env python3
"""SamplePanzer skin artwork (Pillow). Writes vst/images/*.png:

  home_bg.png      HOME page: "SamplePanzer" title and a manga tank whose road
                   wheels are the 8 knobs of the page (positions = WHEELS below,
                   the same numbers as vst/layout.conf)
  browse_bg.png, synth_bg.png, env_bg.png, fx_bg.png   other pages: riveted
                   gunmetal panels with their titles baked in
  wheel.png, wheel_base.png   the HOME knobs: a road wheel that turns with the
                   value over a still rubber tyre
  env_hi.png, env_lo.png      envelope picture filmstrips (meter lines)

Backgrounds cover the plugin area (1280 x 628 from y = 86 of the 1280 x 800
layout), so every coordinate below is a layout coordinate; Y_OFF is removed
when drawing. Run from stmpc/:  python tools/make_art.py
"""
import math
import os
import random
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
VST = os.path.join(HERE, "..", "vst")
OUT = os.path.join(VST, "images")
FONT_B = os.path.join(VST, "fonts", "TitilliumWeb-Bold.ttf")
FONT_S = os.path.join(VST, "fonts", "TitilliumWeb-SemiBold.ttf")

W, H, Y_OFF = 1280, 628, 86
SS = 2                                   # supersampling

# palette (same values as the theme_* lines of layout.conf)
BG_TOP, BG_BOT = (40, 43, 49), (17, 18, 21)
INK = (238, 240, 242)
INK_DIM = (169, 175, 183)
LINE = (74, 79, 87)
PANEL = (34, 37, 42)
OUTL = (10, 11, 13)
G_LIGHT, G_BASE, G_SHADE, G_DEEP = (184, 190, 198), (132, 138, 147), (90, 95, 104), (54, 58, 64)
RED, RED_HI, RED_DK = (216, 30, 40), (255, 96, 92), (118, 12, 18)
LCD_BG, LCD_GRID, LCD_EDGE = (30, 4, 6), (52, 9, 11), (92, 14, 18)
LCD_INK = (255, 66, 54)

# HOME knob positions (layout.conf, tab HOME): the road wheels
WHEEL_Y, WHEEL_R = 604, 44
WHEELS = [103, 256, 410, 563, 717, 870, 1024, 1177]


def P(x, y):
    return (x * SS, (y - Y_OFF) * SS)


def pts(seq):
    return [P(x, y) for x, y in seq]


def font(path, size):
    return ImageFont.truetype(path, int(size * SS))


def vgrad(w, h, top, bot):
    g = Image.new("RGB", (1, h))
    for y in range(h):
        t = y / max(1, h - 1)
        g.putpixel((0, y), tuple(int(a + (b - a) * t) for a, b in zip(top, bot)))
    return g.resize((w, h))


def canvas():
    im = vgrad(W * SS, H * SS, BG_TOP, BG_BOT).convert("RGBA")
    # brushed metal: faint horizontal streaks
    rnd = random.Random(7)
    streak = Image.new("L", (W * SS, H * SS), 0)
    d = ImageDraw.Draw(streak)
    for _ in range(900):
        y = rnd.randrange(H * SS)
        x = rnd.randrange(-200, W * SS)
        d.line([(x, y), (x + rnd.randrange(80, 600), y)], fill=rnd.randrange(6, 20))
    im = Image.composite(Image.new("RGBA", im.size, (255, 255, 255, 255)), im, streak.filter(ImageFilter.GaussianBlur(0.6)))
    return im


def finish(im, name):
    im = im.resize((W, H), Image.LANCZOS).convert("RGB")
    im.save(os.path.join(OUT, name), optimize=True)
    print("wrote", name)


def rivet(d, x, y, r=4):
    cx, cy = P(x, y)
    r *= SS
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=G_DEEP, outline=OUTL, width=SS)
    d.ellipse([cx - r * 0.6, cy - r * 0.7, cx + r * 0.2, cy - r * 0.05], fill=G_LIGHT)


def text(d, x, y, s, size, fill, path=FONT_S, anchor="la", spacing=0, stroke=0, stroke_fill=None):
    f = font(path, size)
    if not spacing:
        d.text(P(x, y), s, font=f, fill=fill, anchor=anchor, stroke_width=stroke * SS, stroke_fill=stroke_fill)
        return
    # letter-spaced text (anchor la / ma / ra on the whole run)
    widths = [d.textlength(c, font=f) for c in s]
    total = sum(widths) + spacing * SS * (len(s) - 1)
    px, py = P(x, y)
    if anchor[0] == "m":
        px -= total / 2
    elif anchor[0] == "r":
        px -= total
    for c, w in zip(s, widths):
        d.text((px, py), c, font=f, fill=fill, anchor="l" + anchor[1], stroke_width=stroke * SS, stroke_fill=stroke_fill)
        px += w + spacing * SS


# ---------------------------------------------------------------- panels

def panel(im, x, y, w, h, title=None, sub=None, red_edge=True):
    """A riveted gunmetal plate with a title tab (layout coordinates)."""
    sh = Image.new("RGBA", im.size, (0, 0, 0, 0))
    ImageDraw.Draw(sh).rounded_rectangle([*P(x + 4, y + 6), *P(x + w + 4, y + h + 6)], 10 * SS, fill=(0, 0, 0, 150))
    im.alpha_composite(sh.filter(ImageFilter.GaussianBlur(6 * SS)))
    d = ImageDraw.Draw(im)
    plate = vgrad(w * SS, h * SS, (52, 56, 63), (30, 32, 37)).convert("RGBA")
    mask = Image.new("L", plate.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w * SS - 1, h * SS - 1], 10 * SS, fill=255)
    im.paste(plate, P(x, y), mask)
    d.rounded_rectangle([*P(x, y), *P(x + w, y + h)], 10 * SS, outline=OUTL, width=2 * SS)
    d.rounded_rectangle([*P(x + 2, y + 2), *P(x + w - 2, y + h - 2)], 9 * SS, outline=(88, 94, 103), width=SS)
    for rx, ry in ((x + 12, y + 12), (x + w - 12, y + 12), (x + 12, y + h - 12), (x + w - 12, y + h - 12)):
        rivet(d, rx, ry, 3.5)
    if title:
        f = font(FONT_B, 20)
        tw = d.textlength(title, font=f) / SS + 2 * (len(title) - 1)  # + letter spacing
        tx, ty = x + 26, y + 9
        # red tab with a cut corner, manga style
        d.polygon(pts([(tx - 8, ty), (tx + tw + 22, ty), (tx + tw + 10, ty + 30), (tx - 8, ty + 30)]), fill=RED, outline=OUTL)
        d.line([*P(tx - 8, ty + 1), *P(tx + tw + 21, ty + 1)], fill=RED_HI, width=SS)
        text(d, tx + 2, ty + 15, title, 20, INK, FONT_B, anchor="lm", spacing=2)
        if sub:
            text(d, tx + tw + 30, ty + 15, sub, 14, INK_DIM, FONT_S, anchor="lm", spacing=1)
        if red_edge:
            d.line([*P(x + 14, y + 44), *P(x + w - 14, y + 44)], fill=(70, 22, 26), width=SS)


def lcd(im, x, y, w, h, grid=True):
    """A red LCD window (the SampleTank screen colour) with a bezel."""
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([*P(x - 6, y - 6), *P(x + w + 6, y + h + 6)], 8 * SS, fill=(18, 19, 22), outline=OUTL, width=2 * SS)
    d.rounded_rectangle([*P(x - 6, y - 6), *P(x + w + 6, y + h + 6)], 8 * SS, outline=(80, 85, 93), width=SS)
    scr = Image.new("RGBA", (w * SS, h * SS), LCD_BG + (255,))
    sd = ImageDraw.Draw(scr)
    if grid:
        for gx in range(0, w * SS, 6 * SS):
            sd.line([(gx, 0), (gx, h * SS)], fill=LCD_GRID)
        for gy in range(0, h * SS, 6 * SS):
            sd.line([(0, gy), (w * SS, gy)], fill=LCD_GRID)
    # inner glow and a glass reflection
    glow = Image.new("L", scr.size, 0)
    ImageDraw.Draw(glow).rectangle([0, 0, w * SS - 1, h * SS - 1], outline=200, width=5 * SS)
    glow = glow.filter(ImageFilter.GaussianBlur(5 * SS))
    scr = Image.composite(Image.new("RGBA", scr.size, LCD_EDGE + (255,)), scr, glow)
    refl = Image.new("L", scr.size, 0)
    ImageDraw.Draw(refl).polygon([(0, 0), (w * SS * 0.42, 0), (w * SS * 0.30, h * SS * 0.45), (0, h * SS * 0.45)], fill=22)
    scr = Image.composite(Image.new("RGBA", scr.size, (255, 255, 255, 255)), scr, refl)
    im.paste(scr, P(x, y))
    d.rectangle([*P(x, y), *P(x + w, y + h)], outline=OUTL, width=SS)


# ---------------------------------------------------------------- HOME

def speed_lines(im):
    """Manga focus lines from behind the tank, very faint."""
    lay = Image.new("RGBA", im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(lay)
    cx, cy = P(640, 470)
    rnd = random.Random(3)
    for i in range(170):
        a = rnd.uniform(0, 2 * math.pi)
        w = rnd.uniform(0.004, 0.014)
        r0, r1 = 520 * SS, 1600 * SS
        d.polygon([(cx + r0 * math.cos(a), cy + r0 * math.sin(a)),
                   (cx + r1 * math.cos(a - w), cy + r1 * math.sin(a - w)),
                   (cx + r1 * math.cos(a + w), cy + r1 * math.sin(a + w))], fill=(0, 0, 0, 70))
    im.alpha_composite(lay)


def halftone(im, x0, y0, x1, y1, step=9, rmax=2.6, colour=(255, 255, 255, 26)):
    """Screentone dots fading towards (x1, y1)."""
    lay = Image.new("RGBA", im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(lay)
    for y in range(y0, y1, step):
        for x in range(x0 + (step // 2 if (y // step) % 2 else 0), x1, step):
            t = 1 - math.hypot((x - x0) / (x1 - x0), (y - y0) / (y1 - y0)) / 1.2
            if t <= 0:
                continue
            r = rmax * t * SS
            cx, cy = P(x, y)
            d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=colour)
    im.alpha_composite(lay)


def title(im):
    """'SamplePanzer': bold italic manga logo, steel 'Sample' + red 'Panzer'."""
    f = font(FONT_B, 96)
    words = [("Sample", (G_LIGHT, (226, 230, 236), G_SHADE)), ("Panzer", (RED, RED_HI, RED_DK))]
    tmp = ImageDraw.Draw(Image.new("L", (1, 1)))
    widths = [tmp.textlength(s, font=f) for s, _ in words]
    tw, th = int(sum(widths) + 40 * SS), int(170 * SS)
    layer = Image.new("RGBA", (tw + 120 * SS, th), (0, 0, 0, 0))
    x = 40 * SS
    for (s, (base, hi, lo)), wdt in zip(words, widths):
        mask = Image.new("L", layer.size, 0)
        ImageDraw.Draw(mask).text((x, 18 * SS), s, font=f, fill=255)
        bbox = mask.getbbox()
        # thick black outline + hard drop shadow
        out = mask.filter(ImageFilter.MaxFilter(17))
        shadow = ImageChops.offset(out, 8 * SS, 8 * SS)
        layer.paste((0, 0, 0, 255), (0, 0), shadow)
        layer.paste(OUTL + (255,), (0, 0), out)
        # cel shading: light top band, base, dark lower band
        top, bot = bbox[1], bbox[3]
        grad = Image.new("RGBA", layer.size, base + (255,))
        gd = ImageDraw.Draw(grad)
        gd.rectangle([0, top, layer.size[0], top + (bot - top) * 0.38], fill=hi + (255,))
        gd.rectangle([0, top + (bot - top) * 0.72, layer.size[0], bot], fill=lo + (255,))
        layer.paste(grad, (0, 0), mask)
        # white rim light
        rim = ImageChops.subtract(mask, ImageChops.offset(mask, 0, 3 * SS))
        layer.paste((255, 255, 255, 230), (0, 0), rim)
        x += wdt + 6 * SS
    # italic: shear to the right
    sh = 0.22
    layer = layer.transform((layer.size[0] + int(th * sh), th), Image.AFFINE, (1, -sh, th * sh * 0.5 + 0 * sh, 0, 1, 0),
                            resample=Image.BICUBIC)
    # speed streaks behind the letters
    d = ImageDraw.Draw(im)
    rnd = random.Random(11)
    for i in range(14):
        y = 112 + i * 7 + rnd.randrange(-2, 3)
        x0 = rnd.randrange(0, 40)
        d.line([*P(x0, y), *P(x0 + rnd.randrange(60, 220), y)], fill=(RED if i % 3 == 0 else (90, 96, 105)), width=2 * SS)
    im.alpha_composite(layer, P(14, 82))


def burst(d, cx, cy, r0, r1, n, fill, outline):
    p = []
    for i in range(2 * n):
        a = math.pi * i / n - math.pi / 2
        r = r1 if i % 2 == 0 else r0
        p.append(P(cx + r * math.cos(a), cy + r * 0.78 * math.sin(a)))
    d.polygon(p, fill=fill, outline=outline)
    d.line(p + [p[0]], fill=outline, width=3 * SS, joint="curve")


def cel_poly(im, poly, base, light, shade, light_frac=0.22, shade_frac=0.25, outline=OUTL, width=4):
    """A cel-shaded polygon: base fill, a light band on top, a shadow band at the bottom."""
    mask = Image.new("L", im.size, 0)
    ImageDraw.Draw(mask).polygon(pts(poly), fill=255)
    bb = mask.getbbox()
    fill = Image.new("RGBA", im.size, base + (255,))
    fd = ImageDraw.Draw(fill)
    hgt = bb[3] - bb[1]
    fd.rectangle([0, bb[1], im.size[0], bb[1] + hgt * light_frac], fill=light + (255,))
    fd.rectangle([0, bb[3] - hgt * shade_frac, im.size[0], bb[3]], fill=shade + (255,))
    im.paste(fill, (0, 0), mask)
    d = ImageDraw.Draw(im)
    p = pts(poly)
    d.line(p + [p[0]], fill=outline, width=width * SS, joint="curve")


def track(im):
    d = ImageDraw.Draw(im)
    x0, x1, y0, y1 = 18, 1262, 538, 712
    r = (y1 - y0) / 2
    # ground shadow and dust behind the rear (left)
    sh = Image.new("RGBA", im.size, (0, 0, 0, 0))
    ImageDraw.Draw(sh).ellipse([*P(30, 694), *P(1250, 724)], fill=(0, 0, 0, 170))
    im.alpha_composite(sh.filter(ImageFilter.GaussianBlur(8 * SS)))
    # tread band
    d.rounded_rectangle([*P(x0, y0), *P(x1, y1)], r * SS, fill=(28, 30, 33), outline=OUTL, width=4 * SS)
    # grousers along the outline: short bars every 22 px of perimeter
    straight = (x1 - x0) - 2 * r
    per = 2 * straight + 2 * math.pi * r
    n = int(per / 22)
    cx_l, cx_r, cy = x0 + r, x1 - r, (y0 + y1) / 2
    for i in range(n):
        s = per * i / n
        if s < straight:                       # top run, rear -> front
            x, y, a = cx_l + s, y0, -math.pi / 2
        elif s < straight + math.pi * r:       # front curve
            a = -math.pi / 2 + (s - straight) / r
            x, y = cx_r + r * math.cos(a), cy + r * math.sin(a)
        elif s < 2 * straight + math.pi * r:   # bottom run
            x, y, a = cx_r - (s - straight - math.pi * r), y1, math.pi / 2
        else:
            a = math.pi / 2 + (s - 2 * straight - math.pi * r) / r
            x, y = cx_l + r * math.cos(a), cy + r * math.sin(a)
        ux, uy = math.cos(a), math.sin(a)
        tx, ty = -uy, ux
        q = [(x + tx * 7 - ux * 2, y + ty * 7 - uy * 2), (x - tx * 7 - ux * 2, y - ty * 7 - uy * 2),
             (x - tx * 6 - ux * 13, y - ty * 6 - uy * 13), (x + tx * 6 - ux * 13, y + ty * 6 - uy * 13)]
        d.polygon(pts(q), fill=(70, 74, 80), outline=OUTL)
        d.line([P(*q[0]), P(*q[1])], fill=(120, 126, 134), width=SS)
    # inner well (where the wheels and their texts sit)
    d.rounded_rectangle([*P(x0 + 16, y0 + 16), *P(x1 - 16, y1 - 16)], (r - 16) * SS, fill=(20, 21, 24), outline=(48, 52, 58), width=2 * SS)
    # wheel recesses + return rollers
    for x in WHEELS:
        cxp, cyp = P(x, WHEEL_Y)
        rr = (WHEEL_R + 10) * SS
        d.ellipse([cxp - rr, cyp - rr, cxp + rr, cyp + rr], fill=(12, 13, 15), outline=(56, 60, 66), width=2 * SS)
    for a, b in zip(WHEELS, WHEELS[1:]):
        m = (a + b) / 2
        cxp, cyp = P(m, y0 + 24)
        rr = 8 * SS
        d.ellipse([cxp - rr, cyp - rr, cxp + rr, cyp + rr], fill=G_SHADE, outline=OUTL, width=2 * SS)
        d.ellipse([cxp - rr * 0.4, cyp - rr * 0.4, cxp + rr * 0.4, cyp + rr * 0.4], fill=G_LIGHT)


def tank(im):
    d = ImageDraw.Draw(im)
    track(im)
    # side skirt over the top run
    cel_poly(im, [(10, 508), (1250, 508), (1270, 522), (1258, 540), (22, 540), (6, 524)],
             G_BASE, G_LIGHT, G_DEEP, 0.3, 0.3)
    d = ImageDraw.Draw(im)
    for x in range(40, 1250, 64):
        rivet(d, x, 531, 3)
    # hazard stripe on the skirt
    d.line([*P(26, 516), *P(1244, 516)], fill=RED, width=3 * SS)
    # hull: rear deck (left), long side, sloped glacis (right = front)
    hull = [(34, 508), (62, 396), (300, 378), (990, 378), (1148, 396), (1252, 476), (1252, 508)]
    cel_poly(im, hull, G_BASE, G_LIGHT, G_SHADE, 0.14, 0.2)
    d = ImageDraw.Draw(im)
    # engine grilles on the rear deck
    for i in range(6):
        gx = 82 + i * 24
        d.polygon(pts([(gx, 412), (gx + 14, 412), (gx + 8, 492), (gx - 6, 492)]), fill=G_DEEP, outline=OUTL)
    # exhaust
    d.rounded_rectangle([*P(40, 440), *P(62, 486)], 6 * SS, fill=(60, 50, 46), outline=OUTL, width=2 * SS)
    # front: headlight + tow hook + number
    d.ellipse([*P(1176, 418), *P(1204, 446)], fill=(250, 236, 180), outline=OUTL, width=3 * SS)
    d.ellipse([*P(1182, 422), *P(1192, 432)], fill=(255, 255, 255))
    text(d, 1150, 478, "SP-01", 24, RED, FONT_B, anchor="rm", spacing=2, stroke=1, stroke_fill=OUTL)
    for x in (320, 980):
        rivet(d, x, 392, 4)
        rivet(d, x, 496, 4)
    # the red screen in the hull (sound + group)
    lcd(im, 300, 390, 640, 110)
    d = ImageDraw.Draw(im)
    text(d, 312, 396, "GROUP", 11, (150, 40, 40), FONT_B, spacing=2)
    text(d, 312, 444, "SOUND", 11, (150, 40, 40), FONT_B, spacing=2)
    # turret
    turret = [(352, 378), (380, 274), (440, 246), (812, 246), (872, 270), (904, 378)]
    cel_poly(im, turret, G_BASE, G_LIGHT, G_SHADE, 0.2, 0.18)
    d = ImageDraw.Draw(im)
    # cupola + hatch
    cel_poly(im, [(476, 248), (490, 228), (586, 228), (600, 248)], G_BASE, G_LIGHT, G_SHADE, 0.35, 0.3)
    d = ImageDraw.Draw(im)
    d.rectangle([*P(508, 222), *P(568, 229)], fill=G_DEEP, outline=OUTL, width=2 * SS)
    # antenna with a red pennant
    d.line([*P(418, 260), *P(384, 226)], fill=OUTL, width=3 * SS)
    d.polygon(pts([(384, 226), (360, 232), (350, 222)]), fill=RED, outline=OUTL)
    # status plate on the turret side
    d.rounded_rectangle([*P(432, 290), *P(842, 352)], 6 * SS, fill=(26, 28, 31), outline=OUTL, width=2 * SS)
    d.line([*P(436, 292), *P(838, 292)], fill=(70, 75, 82), width=SS)
    for x in (446, 828):
        rivet(d, x, 321, 3)
    # red band around the turret
    d.polygon(pts([(375, 290), (432, 290), (432, 304), (372, 304)]), fill=RED, outline=OUTL)
    d.polygon(pts([(842, 290), (884, 290), (888, 304), (842, 304)]), fill=RED, outline=OUTL)
    # gun: mantlet, barrel, fume extractor, muzzle brake
    cel_poly(im, [(900, 272), (936, 268), (948, 300), (936, 344), (900, 340)], G_BASE, G_LIGHT, G_SHADE, 0.3, 0.3)
    cel_poly(im, [(946, 294), (1214, 294), (1214, 314), (946, 314)], G_BASE, G_LIGHT, G_SHADE, 0.35, 0.3, width=3)
    cel_poly(im, [(1040, 288), (1100, 288), (1104, 304), (1100, 320), (1040, 320), (1036, 304)],
             G_BASE, G_LIGHT, G_SHADE, 0.3, 0.3, width=3)
    cel_poly(im, [(1210, 284), (1262, 284), (1262, 324), (1210, 324)], G_BASE, G_LIGHT, G_SHADE, 0.3, 0.3, width=3)
    d = ImageDraw.Draw(im)
    d.rectangle([*P(1224, 292), *P(1248, 298)], fill=OUTL)
    d.rectangle([*P(1224, 310), *P(1248, 316)], fill=OUTL)


def make_home():
    im = canvas()
    speed_lines(im)
    halftone(im, 1280, 86, 820, 380, colour=(255, 255, 255, 22))
    halftone(im, 0, 714, 420, 560, colour=(255, 255, 255, 16))
    title(im)
    d = ImageDraw.Draw(im)
    text(d, 60, 228, "ONE-PRESET SAMPLE ENGINE", 15, INK_DIM, FONT_S, spacing=3)
    # badge (top right) where the version readout sits
    burst(d, 1150, 160, 62, 92, 14, RED, OUTL)
    burst(d, 1150, 160, 50, 74, 14, (236, 48, 52), OUTL)
    tank(im)
    finish(im, "home_bg.png")


# ---------------------------------------------------------------- other pages

def make_browse():
    im = canvas()
    panel(im, 26, 100, 210, 604, "LIBRARIES")
    panel(im, 248, 100, 210, 604, "GROUPS")
    panel(im, 470, 100, 784, 604, "SOUNDS")
    finish(im, "browse_bg.png")


def make_synth():
    im = canvas()
    for y, t, s in ((100, "PITCH", "TUNE / BEND / PAN"), (307, "FILTER", "CUTOFF / RESO"), (514, "PLAY", "VOICE MODE / ENGINE / PART SYNC / GLIDE")):
        panel(im, 26, y, 1228, 190, t, s)
        d = ImageDraw.Draw(im)
        # a red stencil chevron at the right end of the plate
        for i in range(3):
            x = 1180 + i * 18
            d.polygon(pts([(x, y + 82), (x + 12, y + 82), (x + 24, y + 98), (x + 12, y + 114), (x, y + 114), (x + 12, y + 98)]),
                      fill=(RED if i == 2 else (96, 26, 30)), outline=OUTL)
    finish(im, "synth_bg.png")


def make_macro():
    """MACRO sub-page: the performance knobs (8 for ST3), then an LCD with their texts."""
    im = canvas()
    panel(im, 26, 100, 1228, 604, "MACRO", "PERFORMANCE CONTROLS")
    lcd(im, 70, 510, 1140, 180)
    d = ImageDraw.Draw(im)
    for i, m in enumerate("ABCDEFGH"):
        text(d, (96, 662)[i // 4], 542 + 38 * (i % 4), m, 20, RED, FONT_B, anchor="lm")
    finish(im, "macro_bg.png")


def make_duo(name, panels):
    """Two side-by-side plates, each with two rows of four knobs; the lower row
    gets its own sub-title over a thin red rule (layout y 400)."""
    im = canvas()
    for x, (t, s, low) in zip((26, 650), panels):
        panel(im, x, 100, 604, 604, t, s)
        d = ImageDraw.Draw(im)
        d.line([*P(x + 20, 404), *P(x + 584, 404)], fill=(70, 22, 26), width=2 * SS)
        if low:
            text(d, x + 30, 390, low, 15, INK_DIM, FONT_B, anchor="lm", spacing=2)
    finish(im, name)


ENV_GX, ENV_GY, ENV_COL, ENV_H = 52, 170, 8, 120       # graph origin (from the panel), column width, height
ENV_NCOL = 64                                           # columns (engine ST_ENV_COLS2)
ENV_PAD, ENV_DOT = 5, 4.2                               # level 0 / 127 inset from the edges, point radius


def make_env():
    im = canvas()
    for x, t, s in ((26, "AMP ENVELOPE", "ENV 1"), (650, "MOD ENVELOPE", "ENV 2")):
        panel(im, x, 100, 604, 604, t, s)
        gx = x + ENV_GX
        lcd(im, gx - 8, ENV_GY - 8, ENV_NCOL * ENV_COL + 16, ENV_H + 16, grid=False)
        d = ImageDraw.Draw(im)
        for i in range(1, 4):           # level lines
            y = ENV_GY + ENV_H * i / 4
            d.line([*P(gx, y), *P(gx + ENV_NCOL * ENV_COL, y)], fill=LCD_GRID, width=SS)
        for i in range(1, 8):
            xx = gx + ENV_NCOL * ENV_COL * i / 8
            d.line([*P(xx, ENV_GY), *P(xx, ENV_GY + ENV_H)], fill=LCD_GRID, width=SS)
    finish(im, "env_bg.png")


def make_fx():
    im = canvas()
    panel(im, 26, 100, 330, 604, "CHAIN", "5 SLOTS")
    panel(im, 368, 100, 886, 604, "EFFECT")
    lcd(im, 470, 154, 580, 56)
    d = ImageDraw.Draw(im)
    # signal flow arrows between the slot rows
    for i in range(4):
        y = 150 + 70 * (i + 1) + 8 * i + 4
        d.polygon(pts([(127, y - 4), (141, y - 4), (134, y + 4)]), fill=RED)   # list x 36..232 (0.1.23)
    finish(im, "fx_bg.png")


# ---------------------------------------------------------------- knobs and strips

def make_wheel():
    """Road wheel (turning image, pointing up = mid travel) and its tyre (still base)."""
    n = 256
    c = n / 2
    base = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(base)
    d.ellipse([2, 2, n - 3, n - 3], fill=(26, 27, 30), outline=OUTL, width=4)
    d.ellipse([10, 10, n - 11, n - 11], outline=(60, 63, 68), width=3)
    # value scale: 270 degree tick ring printed on the tyre wall
    for i in range(28):
        a = math.radians(135 + 270 * i / 27)
        r0, r1 = c - 8, c - (16 if i % 9 == 0 else 12)
        d.line([(c + r0 * math.cos(a), c + r0 * math.sin(a)), (c + r1 * math.cos(a), c + r1 * math.sin(a))],
               fill=(RED if i % 9 == 0 else (110, 116, 124)), width=3)
    base.save(os.path.join(OUT, "wheel_base.png"))
    wheel = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(wheel)
    r = c - 22
    d.ellipse([c - r, c - r, c + r, c + r], fill=G_BASE, outline=OUTL, width=4)
    # cel shading: light upper-left crescent, dark lower-right
    sh = Image.new("L", (n, n), 0)
    ImageDraw.Draw(sh).ellipse([c - r + 14, c - r + 14, c + r + 18, c + r + 18], fill=255)
    hl = Image.new("L", (n, n), 0)
    ImageDraw.Draw(hl).ellipse([c - r, c - r, c + r, c + r], fill=255)
    hl = ImageChops.subtract(hl, sh)
    wheel.paste(G_LIGHT + (255,), (0, 0), hl)
    d.ellipse([c - r, c - r, c + r, c + r], outline=OUTL, width=4)
    # spoke holes
    for i in range(6):
        a = math.radians(-90 + 30 + 60 * i)
        hx, hy, hr = c + r * 0.6 * math.cos(a), c + r * 0.6 * math.sin(a), r * 0.17
        d.ellipse([hx - hr, hy - hr, hx + hr, hy + hr], fill=(24, 25, 28), outline=OUTL, width=3)
    # hub with bolts
    hr = r * 0.34
    d.ellipse([c - hr, c - hr, c + hr, c + hr], fill=G_SHADE, outline=OUTL, width=3)
    for i in range(5):
        a = math.radians(-90 + 72 * i)
        bx, by = c + hr * 0.62 * math.cos(a), c + hr * 0.62 * math.sin(a)
        d.ellipse([bx - 4, by - 4, bx + 4, by + 4], fill=G_LIGHT, outline=OUTL)
    # red pointer: a painted mark from the hub to the rim (up = middle)
    d.polygon([(c - 7, c - hr - 2), (c + 7, c - hr - 2), (c + 5, c - r + 3), (c - 5, c - r + 3)], fill=RED, outline=OUTL)
    d.ellipse([c - 8, c - r - 2, c + 8, c - r + 14], fill=RED_HI, outline=OUTL, width=2)
    wheel.save(os.path.join(OUT, "wheel.png"))
    print("wrote wheel.png, wheel_base.png")


ENV_FRAMES = 102                    # 102 x 120 px = 12240 px (MAX_STRIP 12288 in shadow_skin.py)


def make_env_strips():
    """One column of the envelope picture = three stacked meters (tools/make_layout.py):
    env_hi  frame k = bright line up to the curve's top edge, soft 1 px top, over a faint fill,
    env_lo  frame k = LCD-background fill up to the bottom edge, drawn over it: what stays is the line
            from the bottom edge to the top edge (2 px at least),
    env_dot frame k = a stage point centred on the line at level k (frame 0 = none).
    ENV_FRAMES frames of ENV_H px stay under MPC's 12288 px strip limit, about 1 px per level."""
    hi_c = LCD_INK + (255,)
    soft = LCD_INK + (110,)
    fill = tuple(int(b + (a - b) * 0.16) for a, b in zip(LCD_INK, LCD_BG)) + (255,)
    bg = LCD_BG + (255,)

    def px(k):                     # line top / point centre above the column bottom
        return ENV_PAD + k / (ENV_FRAMES - 1) * (ENV_H - 2 * ENV_PAD)

    def put(name, draw):
        im = Image.new("RGBA", (ENV_COL * SS, ENV_H * ENV_FRAMES * SS), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        for k in range(ENV_FRAMES):
            draw(d, k, k * ENV_H)
        im = im.resize((ENV_COL, ENV_H * ENV_FRAMES), Image.LANCZOS)
        im.save(os.path.join(OUT, name), optimize=True)
        print("wrote", name)

    def hi(d, k, y0):
        top = y0 + ENV_H - px(k) - 1.0
        d.rectangle([0, top * SS, ENV_COL * SS - 1, (y0 + ENV_H) * SS - 1], fill=hi_c)
        d.rectangle([0, (top - 1) * SS, ENV_COL * SS - 1, top * SS], fill=soft)

    def lo(d, k, y0):
        bot = y0 + ENV_H - px(k) + 1.5          # 2.5 px under the top edge of a flat line
        if bot < y0 + ENV_H:
            d.rectangle([0, bot * SS, ENV_COL * SS - 1, (y0 + ENV_H) * SS - 1], fill=fill)

    def dot(d, k, y0):
        if k == 0:
            return
        cy, cx, r = y0 + ENV_H - px(k) + 0.25, ENV_COL / 2, ENV_DOT
        d.ellipse([(cx - r) * SS, (cy - r) * SS, (cx + r) * SS, (cy + r) * SS], fill=bg)
        r -= 1.2
        d.ellipse([(cx - r) * SS, (cy - r) * SS, (cx + r) * SS, (cy + r) * SS], fill=hi_c)

    put("env_hi.png", hi)
    put("env_lo.png", lo)
    put("env_dot.png", dot)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    # HOME now comes from the painted picture (tools/make_home.py); "--drawn-home"
    # rebuilds the old drawn tank and its wheel knobs.
    if "--drawn-home" in sys.argv:
        make_home()
        make_wheel()
    make_browse()
    make_synth()
    make_macro()
    make_env()
    make_duo("lfo_bg.png", (("LFO 1", "PER VOICE", "MODULATION"), ("LFO 2", "PER CHANNEL", "MODULATION")))
    make_duo("vel_bg.png", (("VELOCITY", "MOD AMOUNTS", "MORE"), ("RANGE", "PART", "VELOCITY RANGE")))
    make_fx()
    make_env_strips()
