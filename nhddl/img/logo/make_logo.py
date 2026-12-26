# Draws the NHDDL logo: img/logo/logo.png and a preview on a dark background.
# Run: uv run --with pillow python make_logo.py logo.png preview.png
# Then embed logo.png as LOGO_PNG in include/ui/icons.h.
import sys
from PIL import Image, ImageDraw, ImageFilter

SS = 8
H = 96
U = 9 * SS                 # letters are 7 units tall
CAP = 7 * U
T = int(1.55 * U)          # stroke
R = T // 3                 # corner rounding
h = H * SS
top = (h - CAP) // 2
w = 900 * SS
mask = Image.new("L", (w, h), 0)
d = ImageDraw.Draw(mask)

def rect(x0, y0, x1, y1, r=R, corners=None, fill=255):
    d.rounded_rectangle([x0, y0, x1, y1], radius=r, fill=fill, corners=corners)

def letter_N(x, lw):
    rect(x, top, x + T, top + CAP)
    rect(x + lw - T, top, x + lw, top + CAP)
    # diagonal as a parallelogram from top-left to bottom-right
    d.polygon([(x, top), (x + T * 1.15, top), (x + lw, top + CAP), (x + lw - T * 1.15, top + CAP)], fill=255)
    return lw

def letter_H(x, lw):
    rect(x, top, x + T, top + CAP)
    rect(x + lw - T, top, x + lw, top + CAP)
    rect(x, top + CAP // 2 - T // 2, x + lw, top + CAP // 2 + T // 2, r=0)
    return lw

def letter_D(x, lw):
    rr = int(CAP * 0.42)
    rect(x, top, x + lw, top + CAP, r=rr, corners=(False, True, True, False))
    rect(x + T, top + T, x + lw - T, top + CAP - T, r=max(1, rr - T), corners=(False, True, True, False), fill=0)
    return lw

def letter_L(x, lw):
    rect(x, top, x + T, top + CAP)
    rect(x, top + CAP - T, x + lw, top + CAP)
    return lw

gap = int(0.95 * U)
x = 4 * U
x += letter_N(x, int(5.4 * U)) + gap
x += letter_H(x, int(5.4 * U)) + gap
x += letter_D(x, int(5.6 * U)) + gap
x += letter_D(x, int(5.6 * U)) + gap
lstart = x
x += letter_L(x, int(4.4 * U))
# packets leaving along the L's base, fading out: the network motif
y1 = top + CAP
for i, (sz, a) in enumerate(((1.0, 230), (0.78, 160), (0.56, 95))):
    s = int(T * sz)
    x += int(0.75 * U) if i == 0 else int(0.6 * U)
    rect(x, y1 - s, x + s, y1, r=max(1, s // 5), fill=a)
    x += s

# forward slant
shear = 0.16
mask = mask.transform(mask.size, Image.AFFINE, (1, shear, -shear * h, 0, 1, 0), Image.BICUBIC)
bb = mask.getbbox()
pad = 6 * SS
mask = mask.crop((bb[0] - pad, 0, bb[2] + pad, h))
w2 = mask.width

# gradient: cyan on the left to blue on the right
c0, c1 = (0x40, 0x90, 0xFF), (0x2E, 0xE6, 0xF2)
lin = Image.linear_gradient("L").transpose(Image.ROTATE_90).transpose(Image.FLIP_LEFT_RIGHT).resize((w2, h))
grad = Image.merge("RGB", [lin.point(lambda v, k=k: int(c0[k] + (c1[k] - c0[k]) * v / 255)) for k in range(3)])
# top highlight: lightens the upper half slightly, fading out downwards
hl = Image.linear_gradient("L").resize((w2, h)).point(lambda v: int(max(0, 60 - v * 0.5)))
grad = Image.composite(Image.new("RGB", (w2, h), (255, 255, 255)), grad, hl)

glow = mask.filter(ImageFilter.GaussianBlur(6 * SS)).point(lambda v: int(v * 0.45))
out = Image.new("RGBA", (w2, h), (0, 0, 0, 0))
g = Image.new("RGBA", (w2, h), (0x40, 0x90, 0xFF, 0)); g.putalpha(glow)
out.alpha_composite(g)
fg = grad.convert("RGBA"); fg.putalpha(mask)
out.alpha_composite(fg)
fw = round(w2 / SS)
out = out.resize((fw, H), Image.LANCZOS)
out.save(sys.argv[1], optimize=True)
bg = Image.new("RGBA", (640, 448), (0x0A, 0x0C, 0x12, 255))
bg.alpha_composite(out, ((640 - fw) // 2, 448 // 4))
bg.convert("RGB").save(sys.argv[2])
print(fw, H)
