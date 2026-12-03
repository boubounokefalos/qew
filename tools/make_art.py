#!/usr/bin/env python3
"""Qew's XMB art: art/ICON0.PNG (144x80), art/PIC1.PNG (480x272) and the frames of
the animated icon (build/icon1/*.png, which tools/make_icon1.sh turns into
art/ICON1.PMF), plus docs/xmb-preview.png and build/icon-anim.gif to look at.

The mark: the letter Q as a record. The round part is a vinyl disc (grooves,
turquoise label), the tail is a tonearm resting on it: a pivot base with its
counterweight, a thin metal arm, an angled headshell.

    make_art.py            ICON0, PIC1, previews
    make_art.py --frames   also the ICON1 frames and the GIF preview

The animation is a seamless loop: the record turns twice at 33 1/3 rpm
(108 pictures at 29.97 fps, 3.6 s), the label pulses on four beats, and the
arm sways a little as it tracks."""
import math, os, sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
COMFORTAA = os.path.expanduser("~/.local/share/fonts/Comfortaa-VariableFont_wght.ttf")
if not os.path.exists(COMFORTAA):
    COMFORTAA = "/usr/local/share/fonts/Comfortaa-VariableFont_wght.ttf"

BG0, BG1 = (17, 21, 24), (26, 32, 36)
VINYL, GROOVE, SHINE = (28, 33, 37), (44, 52, 58), (70, 82, 90)
TEAL, CORAL = (46, 196, 182), (255, 138, 92)
FG0, FG4 = (242, 245, 247), (125, 139, 147)
METAL, METAL_DK, METAL_LT = (196, 205, 211), (104, 116, 124), (236, 241, 244)
SS = 4
FRAMES = 108          # two turns at 33 1/3 rpm, 29.97 fps
BEATS = 4             # beats in the loop (133 bpm)


def mix(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


def disc(S, cx, cy, r, groove, spin, beat):
    """The record: grooves and shine stay put (light doesn't turn), the label turns."""
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=VINYL + (255,))
    d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=groove + (255,), width=max(1, int(S * 0.012)))
    for i in range(7):
        gr = r * (0.88 - i * 0.075)
        d.ellipse([cx - gr, cy - gr, cx + gr, cy + gr], outline=groove + (255,),
                  width=max(1, int(S * 0.006 * (1 + (groove != GROOVE)))))
    # a light sweep across the grooves
    sweep = Image.new("L", (S, S), 0)
    sd = ImageDraw.Draw(sweep)
    box = [cx - r * 0.95, cy - r * 0.95, cx + r * 0.95, cy + r * 0.95]
    sd.pieslice(box, 200, 245, fill=60)
    sd.pieslice(box, 20, 65, fill=35)
    sweep = sweep.filter(ImageFilter.GaussianBlur(S * 0.02))
    hole = Image.new("L", (S, S), 0)
    ImageDraw.Draw(hole).ellipse([cx - r * 0.36, cy - r * 0.36, cx + r * 0.36, cy + r * 0.36], fill=255)
    sweep.paste(0, mask=hole)
    img.paste(Image.new("RGBA", (S, S), SHINE + (255,)), mask=sweep)

    # the beat: a soft turquoise ring round the label
    lr = r * 0.33
    if beat > 0.01:
        g = Image.new("L", (S, S), 0)
        gw = r * 0.10
        ImageDraw.Draw(g).ellipse([cx - lr - gw, cy - lr - gw, cx + lr + gw, cy + lr + gw], fill=int(200 * beat))
        g = g.filter(ImageFilter.GaussianBlur(S * 0.025))
        img.paste(Image.new("RGBA", (S, S), TEAL + (255,)), mask=g.point(lambda v: v // 2))

    # the label, drawn upright, then turned by spin (degrees, clockwise)
    lab = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ld = ImageDraw.Draw(lab)
    ld.ellipse([cx - lr, cy - lr, cx + lr, cy + lr], fill=mix(TEAL, FG0, 0.12 * beat) + (255,))
    # a darker half, so the turning shows
    ld.pieslice([cx - lr, cy - lr, cx + lr, cy + lr], 180, 360, fill=mix(TEAL, BG0, 0.18) + (255,))
    ld.ellipse([cx - lr * 0.62, cy - lr * 0.62, cx + lr * 0.62, cy + lr * 0.62],
               outline=mix(TEAL, BG0, 0.32) + (255,), width=max(1, int(S * 0.008)))
    # a coral dot near the edge
    dr, dd = lr * 0.15, lr * 0.80
    ld.ellipse([cx - dr, cy - dd - dr, cx + dr, cy - dd + dr], fill=CORAL + (255,))
    lab = lab.rotate(-spin, resample=Image.BICUBIC, center=(cx, cy))
    img.alpha_composite(lab)
    sp = r * 0.05
    ImageDraw.Draw(img).ellipse([cx - sp, cy - sp, cx + sp, cy + sp], fill=BG0 + (255,))
    return img


def tonearm(S, cx, cy, r, scale, sway, shadow=True):
    """The tail of the Q. Pivot at the lower right, the stylus on the outer grooves."""
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    w = S * 0.030 * scale                                   # the arm tube
    pv = (S * 0.855, S * 0.855)                             # pivot
    # rest direction: towards the record's centre, a little off so the head sits on the grooves
    base = math.atan2(cy + r * 0.52 - pv[1], cx + r * 0.52 - pv[0]) + math.radians(sway)
    ux, uy = math.cos(base), math.sin(base)
    px, py = -uy, ux
    L = math.hypot(cx + r * 0.52 - pv[0], cy + r * 0.52 - pv[1])
    elbow = (pv[0] + ux * L * 0.80, pv[1] + uy * L * 0.80)  # where the headshell starts
    # the headshell bends 22 degrees towards the inside, as a real one is offset
    hb = base - math.radians(22)
    hx, hy = math.cos(hb), math.sin(hb)
    hpx, hpy = -hy, hx
    hl, hw = S * 0.13 * scale ** 0.5, S * 0.066 * scale ** 0.5
    h0 = elbow
    h1 = (h0[0] + hx * hl, h0[1] + hy * hl)

    def quad(a, b, half):
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy) or 1
        nx, ny = -dy / n * half, dx / n * half
        return [(a[0] + nx, a[1] + ny), (b[0] + nx, b[1] + ny), (b[0] - nx, b[1] - ny), (a[0] - nx, a[1] - ny)]

    def rounded_line(dr, a, b, width, col):
        dr.line([a, b], fill=col, width=int(width))
        for p in (a, b):
            dr.ellipse([p[0] - width / 2, p[1] - width / 2, p[0] + width / 2, p[1] + width / 2], fill=col)

    if shadow:
        sh = Image.new("L", (S, S), 0)
        sd = ImageDraw.Draw(sh)
        o = S * 0.025
        sd.line([(pv[0] + o, pv[1] + o), (elbow[0] + o, elbow[1] + o)], fill=170, width=int(w * 1.6))
        sd.polygon([(x + o, y + o) for x, y in quad(h0, h1, hw / 2)], fill=170)
        sh = sh.filter(ImageFilter.GaussianBlur(S * 0.014))
        img.paste(Image.new("RGBA", (S, S), (0, 0, 0, 255)), mask=sh.point(lambda v: v * 2 // 3))

    # counterweight behind the pivot: a short fat cylinder on the arm's line
    cw0 = (pv[0] - ux * S * 0.030, pv[1] - uy * S * 0.035)
    cw1 = (pv[0] - ux * S * 0.095, pv[1] - uy * S * 0.095)
    d.polygon(quad(cw0, cw1, S * 0.042 * scale ** 0.5), fill=METAL_DK + (255,))
    d.line(quad(cw0, cw1, S * 0.042 * scale ** 0.5)[1:3], fill=(70, 80, 86, 255), width=max(1, int(S * 0.006)))
    # pivot base: a ring and a cap
    br = S * 0.066 * scale ** 0.5
    d.ellipse([pv[0] - br, pv[1] - br, pv[0] + br, pv[1] + br], fill=(46, 54, 60, 255),
              outline=METAL_DK + (255,), width=max(1, int(S * 0.008)))
    # the arm tube, lit along one side
    rounded_line(d, pv, elbow, w, METAL + (255,))
    d.line([(pv[0] + px * w * 0.22, pv[1] + py * w * 0.22), (elbow[0] + px * w * 0.22, elbow[1] + py * w * 0.22)],
           fill=METAL_LT + (255,), width=max(1, int(w * 0.35)))
    cr = br * 0.45
    d.ellipse([pv[0] - cr, pv[1] - cr, pv[0] + cr, pv[1] + cr], fill=METAL + (255,))
    # headshell: coral, with the finger lift sticking out to the side
    fl0 = (h0[0] + hx * hl * 0.35 + hpx * hw * 0.5, h0[1] + hy * hl * 0.35 + hpy * hw * 0.5)
    fl1 = (fl0[0] + hpx * hw * 0.75 + hx * hw * 0.25, fl0[1] + hpy * hw * 0.75 + hy * hw * 0.25)
    rounded_line(d, fl0, fl1, max(2, w * 0.55), METAL + (255,))
    d.polygon(quad(h0, h1, hw / 2), fill=CORAL + (255,))
    # the cartridge's front edge, darker, where the stylus is
    c0 = (h1[0] - hx * hl * 0.30, h1[1] - hy * hl * 0.30)
    d.polygon(quad(c0, h1, hw / 2 * 0.86), fill=mix(CORAL, BG0, 0.35) + (255,))
    return img


def mark(size, groove=GROOVE, arm=1.0, spin=0.0, sway=0.0, beat=0.0):
    """The Q-record mark, size x size, RGBA, drawn at SS x."""
    S = size * SS
    cx, cy, r = S * 0.44, S * 0.44, S * 0.40
    img = disc(S, cx, cy, r, groove, spin, beat)
    img.alpha_composite(tonearm(S, cx, cy, r, arm, sway))
    return img.resize((size, size), Image.LANCZOS)


def background(w, h):
    """The app's background: dark, a turquoise glow at the left, coral at the right."""
    img = Image.new("RGB", (w, h), BG0)
    px = img.load()
    for x in range(w):
        t = x / (w - 1)
        c = mix(BG0, TEAL, 0.10 * max(0.0, 1 - t * 2.6) ** 1.5)
        c = mix(c, CORAL, 0.09 * max(0.0, t * 2.6 - 1.6) ** 1.5)
        for y in range(h):
            v = 1 - 0.25 * (y / h)  # a little darker towards the bottom
            px[x, y] = tuple(round(ch * v) for ch in c)
    return img


_card = None


def card():
    """The icon's backdrop. Full 144x80, square corners: ICON1 is a video and can't be
    see-through, so ICON0 is the same shape and the XMB's switch between them doesn't show."""
    global _card
    if _card is None:
        _card = background(144 * SS, 80 * SS).resize((144, 80), Image.LANCZOS).convert("RGBA")
        d = ImageDraw.Draw(_card)
        f = ImageFont.truetype(COMFORTAA, 28)
        try:
            f.set_variation_by_axes([700])
        except Exception:
            pass
        d.text((82, 40), "qew", font=f, fill=FG0, anchor="lm")
    return _card


def icon_frame(i):
    """Picture i of the loop; picture 0 is ICON0."""
    t = i / FRAMES
    spin = 720.0 * t
    ph = (t * BEATS) % 1.0
    beat = math.exp(-ph * 7.0)                         # a quick flash on each beat, fading
    sway = 1.2 * math.sin(2 * math.pi * t * 2 + 0.6)   # one sway per turn: the record isn't flat
    img = card().copy()
    img.alpha_composite(mark(74, groove=(58, 68, 76), arm=1.05, spin=spin, sway=sway, beat=beat), (4, 3))
    return img


def icon0():
    return icon_frame(0)


def pic1():
    img = background(480, 272).convert("RGBA")
    big = mark(300, arm=0.8)
    # dim it so the XMB's text stays readable
    a = big.getchannel("A").point(lambda v: v * 0.55)
    big.putalpha(a)
    img.alpha_composite(big, (232, 6))
    return img.convert("RGB")


def banner(w=1600, h=480):
    """docs/banner.png, the README's header: the mark and the name on the app's
    background, a line under them. Drawn at 2x for sharp screens."""
    img = background(w, h).convert("RGBA")
    # soft glows behind the mark (teal) and at the far right (coral)
    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse([int(w * 0.10), int(h * -0.10), int(w * 0.48), int(h * 1.10)], fill=TEAL + (34,))
    gd.ellipse([int(w * 0.78), int(h * 0.30), int(w * 1.10), int(h * 1.30)], fill=CORAL + (22,))
    img.alpha_composite(glow.filter(ImageFilter.GaussianBlur(h * 0.22)))
    ms = int(h * 0.74)
    mk = mark(ms, groove=(58, 68, 76), arm=0.8, spin=28)
    mx, my = int(w * 0.17), (h - ms) // 2
    img.alpha_composite(mk, (mx, my))
    d = ImageDraw.Draw(img)
    f = ImageFont.truetype(COMFORTAA, int(h * 0.36))
    try:
        f.set_variation_by_axes([700])
    except Exception:
        pass
    tx = mx + ms + int(w * 0.035)
    d.text((tx, int(h * 0.44)), "qew", font=f, fill=FG0, anchor="ls")
    s = ImageFont.truetype(COMFORTAA, int(h * 0.055))
    try:
        s.set_variation_by_axes([500])
    except Exception:
        pass
    # what it is: both modes, and the apps the controller mode drives
    d.text((tx + int(h * 0.01), int(h * 0.58)), "a two-deck DJ player on the PSP",
           font=s, fill=FG4, anchor="ls")
    d.text((tx + int(h * 0.01), int(h * 0.67)), "and a USB-MIDI controller for Mixxx, openDJ and VirtualDJ",
           font=s, fill=FG4, anchor="ls")
    # the deck colours, a short line each under the tagline
    y = int(h * 0.74)
    lw = int(h * 0.010)
    d.rounded_rectangle([tx + int(h * 0.01), y, tx + int(h * 0.15), y + lw], lw, fill=TEAL)
    d.rounded_rectangle([tx + int(h * 0.18), y, tx + int(h * 0.32), y + lw], lw, fill=CORAL)
    return img.convert("RGB")


def main():
    os.makedirs(os.path.join(ROOT, "art"), exist_ok=True)
    ic, pc = icon0(), pic1()
    ic.convert("RGB").save(os.path.join(ROOT, "art", "ICON0.PNG"))
    pc.save(os.path.join(ROOT, "art", "PIC1.PNG"))
    # preview: the XMB puts the icon at about (40, 100) and the title to its right
    prev = pc.convert("RGBA")
    prev.alpha_composite(ic, (36, 96))
    d = ImageDraw.Draw(prev)
    f = ImageFont.truetype("/usr/share/fonts/noto/NotoSans-Regular.ttf", 13)
    d.text((190, 112), "Qew", font=f, fill=FG0)
    d.text((190, 132), "DJ player and USB-MIDI controller", font=ImageFont.truetype(
        "/usr/share/fonts/noto/NotoSans-Regular.ttf", 10), fill=FG4)
    prev.convert("RGB").resize((960, 544), Image.LANCZOS).save(os.path.join(ROOT, "docs", "xmb-preview.png"))
    ic.resize((288, 160), Image.LANCZOS).save(os.path.join(ROOT, "docs", "icon0-2x.png"))
    banner().save(os.path.join(ROOT, "docs", "banner.png"), optimize=True)
    if "--frames" in sys.argv:
        out = os.path.join(ROOT, "build", "icon1")
        os.makedirs(out, exist_ok=True)
        frames = []
        for i in range(FRAMES):
            f = icon_frame(i).convert("RGB")
            f.save(os.path.join(out, "%03d.png" % i))
            frames.append(f.resize((288, 160), Image.LANCZOS))
        frames[0].save(os.path.join(ROOT, "build", "icon-anim.gif"), save_all=True, append_images=frames[1:],
                       duration=33, loop=0)
    print("art written")


main()
