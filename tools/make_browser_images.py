# Builds the MPC browser images from the artwork in art/browser/ (needs Pillow; run once, results are kept):
#   python tools/make_browser_images.py [--arrow] [output folder]
# soundsmode.png 270x110 (Sounds mode tile), trackedit.png 64x64 (TRACK EDIT button, round;
# --arrow adds the white arrow of the MPC's own icons, which hides the tank).
import os, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'art', 'browser')
ARROW = '--arrow' in sys.argv
if ARROW: sys.argv.remove('--arrow')
out = sys.argv[1] if len(sys.argv) > 1 else here
K = 8

def mask(size, draw):
    m = Image.new('L', (size[0] * K, size[1] * K), 0)
    draw(ImageDraw.Draw(m))
    return m.resize(size, Image.LANCZOS)

def sharpen(im): return im.filter(ImageFilter.UnsharpMask(0.6, 60, 0))

t = Image.open(os.path.join(here, 'tile_source.jpg')).convert('RGB')
w, h = t.size
cw = min(w, h * 270 / 110); ch = cw * 110 / 270
t = sharpen(t.resize((270, 110), Image.LANCZOS, box=((w - cw) / 2, (h - ch) / 2, (w + cw) / 2, (h + ch) / 2)))
t.putalpha(mask((270, 110), lambda d: d.rounded_rectangle((0, 0, 270 * K - 1, 110 * K - 1), 4 * K, fill=255)))
t.save(os.path.join(out, 'soundsmode.png'), optimize=True)

def icon(radius, cy, arrow):
    s = Image.open(os.path.join(here, 'icon_source.jpg')).convert('RGB')
    n = s.size[0]
    im = sharpen(s.resize((64, 64), Image.LANCZOS, box=(n * (.5 - radius), n * (cy - radius), n * (.5 + radius), n * (cy + radius))))
    if arrow:
        def shape(d, grow=0):
            q = (5 + grow) * K
            pts = [(20, 32), (44, 32)], [(34, 22), (44, 32), (34, 42)]
            for p in pts:
                p = [(x * K, y * K) for x, y in p]
                d.line(p, fill=255, width=int(q), joint='curve')
                for x, y in p: d.ellipse((x - q / 2, y - q / 2, x + q / 2, y + q / 2), fill=255)
        g = mask((64, 64), lambda d: shape(d, 3)).filter(ImageFilter.GaussianBlur(1.6))
        im.paste((0, 0, 0), (0, 0), g)
        im.paste((255, 255, 255), (0, 0), mask((64, 64), shape))
    im.putalpha(mask((64, 64), lambda d: d.ellipse((0, 0, 64 * K - 1, 64 * K - 1), fill=255)))
    return im

if __name__ == '__main__':
    icon(.46, .5, ARROW).save(os.path.join(out, 'trackedit.png'), optimize=True)
