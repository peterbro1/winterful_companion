"""Generate a pixel-art English cream golden retriever on a 96x96 grid, facing right.

python make_retriever.py            -> writes ../retriever_sprites.h and ../preview/retriever_*
python make_retriever.py stand sit  -> only render previews for the named poses (fast iteration)

Each body part is drawn with smooth spline shapes at 4x resolution, then reduced to pixel art by
majority vote per pixel (crisp edges, exact palette colours, no blur), outlined on its own, and
stacked back-to-front so overlapping parts (near legs, ear, jaw) read as separate shapes.
"""
import math
import pathlib
import sys
from PIL import Image, ImageChops, ImageDraw

N = 96          # sprite size
S = 4           # supersampling factor
GROUND = 86     # paw-bottom row
XO = -2         # nudges the whole dog left so the nose stays inside the grid
OUT = pathlib.Path(__file__).resolve().parent.parent

PALETTE = [
    None,
    (96, 78, 68),     # 1  outline
    (255, 253, 247),  # 2  fur highlight
    (247, 240, 224),  # 3  fur
    (229, 216, 190),  # 4  fur shade
    (205, 185, 150),  # 5  deep shade (far legs)
    (236, 208, 156),  # 6  golden feathering / ears
    (210, 172, 112),  # 7  golden shade
    (34, 26, 26),     # 8  nose / eyes
    (255, 255, 255),  # 9  eye shine
    (236, 112, 128),  # 10 tongue
    (140, 54, 66),    # 11 mouth
    (208, 56, 50),    # 12 bandana
    (150, 34, 34),    # 13 bandana shade
    (140, 200, 235),  # 14 zzz / woof
]
(OUTLINE, HI, FUR, SHADE, DEEP, GOLD, GOLD_DK, BLACK, SHINE,
 TONGUE, MOUTH, RED, RED_DK, BLUE) = range(1, 15)


# ---- geometry helpers ------------------------------------------------------------------------
def smooth(pts, closed=True, steps=6):
    """Catmull-Rom spline through the control points."""
    out, n = [], len(pts)
    for i in range(n if closed else n - 1):
        p0 = pts[(i - 1) % n] if closed else pts[max(i - 1, 0)]
        p1, p2 = pts[i], pts[(i + 1) % n]
        p3 = pts[(i + 2) % n] if closed else pts[min(i + 2, n - 1)]
        for s in range(steps):
            t = s / steps
            out.append(tuple(
                0.5 * (2 * p1[k] + (p2[k] - p0[k]) * t
                       + (2 * p0[k] - 5 * p1[k] + 4 * p2[k] - p3[k]) * t * t
                       + (3 * p1[k] - p0[k] - 3 * p2[k] + p3[k]) * t * t * t) for k in (0, 1)))
    if not closed:
        out.append(pts[-1])
    return out


def rot(pts, deg, pivot):
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    px, py = pivot
    return [(px + (x - px) * c - (y - py) * s, py + (x - px) * s + (y - py) * c) for x, y in pts]


def move(pts, dx=0, dy=0):
    return [(x + dx, y + dy) for x, y in pts]


def polar(p, deg, length):
    a = math.radians(deg)
    return (p[0] + math.cos(a) * length, p[1] + math.sin(a) * length)


# ---- layers ------------------------------------------------------------------------------------
class Layer:
    """One body part at S x resolution; pixel values are palette indices (0 = empty)."""

    def __init__(self):
        self.im = Image.new("L", (N * S, N * S), 0)
        self.d = ImageDraw.Draw(self.im)

    @staticmethod
    def _p(x, y):
        return ((x + XO) * S, y * S)

    def blob(self, pts, c, steps=6):
        self.d.polygon([self._p(*p) for p in smooth(pts, steps=steps)], fill=c)

    def poly(self, pts, c):
        self.d.polygon([self._p(*p) for p in pts], fill=c)

    def ell(self, cx, cy, rx, ry, c):
        x0, y0 = self._p(cx - rx, cy - ry)
        x1, y1 = self._p(cx + rx, cy + ry)
        self.d.ellipse([x0, y0, x1, y1], fill=c)

    def capsule(self, a, b, w, c):
        self.d.line([self._p(*a), self._p(*b)], fill=c, width=max(1, round(w * S)))
        for p in (a, b):
            self.ell(p[0], p[1], w / 2, w / 2, c)

    def clipped(self, draw_fn):
        """Draw shading/highlights, but only where this part already has pixels."""
        tmp = Layer()
        draw_fn(tmp)
        mask = ImageChops.multiply(self.im.point(lambda v: 255 if v else 0),
                                   tmp.im.point(lambda v: 255 if v else 0))
        self.im.paste(tmp.im, (0, 0), mask)
        return self

    def pixels(self):
        """Majority-vote reduction to N x N, then a 1 px outline around this part."""
        hist = self.im.histogram()
        cover = {c: list(self.im.point(lambda v, c=c: 255 if v == c else 0).reduce(S).get_flattened_data())
                 for c in range(1, 256) if hist[c]}
        solid = list(self.im.point(lambda v: 255 if v else 0).reduce(S).get_flattened_data())
        out = [0] * (N * N)
        for i in range(N * N):
            if solid[i] >= 128:
                out[i] = max(cover, key=lambda c: cover[c][i])
        edge = []
        for y in range(N):
            for x in range(N):
                if out[y * N + x]:
                    continue
                for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                    if 0 <= nx < N and 0 <= ny < N and out[ny * N + nx] not in (0, OUTLINE, BLUE):
                        edge.append(y * N + x)
                        break
        for i in edge:
            out[i] = OUTLINE
        return out


def compose(layers):
    img = [0] * (N * N)
    for layer in layers:
        if layer is None:
            continue
        for i, v in enumerate(layer.pixels()):
            if v:
                img[i] = v
    return img


def put(img, x, y, c):
    x += XO
    if 0 <= x < N and 0 <= y < N:
        img[y * N + x] = c


# ---- body parts --------------------------------------------------------------------------------
def leg_front(shoulder, a_upper, a_lower, base, shade, feather):
    lay = Layer()
    elbow = polar(shoulder, a_upper, 11)
    paw = polar(elbow, a_lower, 18)
    back = polar(elbow, a_lower, 7)
    # feathering trails behind the upper foreleg
    lay.blob([polar(elbow, a_lower + 90, 2), polar(elbow, a_lower + 140, 5),
              polar(back, a_lower + 120, 5), polar(back, a_lower + 95, 3),
              polar(back, a_lower, 4)], feather)
    lay.capsule(shoulder, elbow, 9, base)
    lay.capsule(elbow, paw, 6, base)
    lay.ell(paw[0] + 1.8, paw[1] + 0.3, 3.6, 2.3, base)
    lay.clipped(lambda t: t.capsule(polar(shoulder, a_upper + 90, -2.5), polar(paw, a_lower + 90, -2), 2.5, shade))
    return lay


def leg_hind(hip, a_thigh, a_gaskin, a_meta, base, shade, feather):
    lay = Layer()
    stifle = polar(hip, a_thigh, 13)
    hock = polar(stifle, a_gaskin, 12)
    paw = polar(hock, a_meta, 9)
    # "trousers": long feathering down the back of the thigh
    lay.blob([polar(hip, a_thigh + 150, 4), polar(hip, a_thigh + 125, 9),
              polar(stifle, a_gaskin + 100, 6), polar(hock, a_gaskin + 80, 3),
              polar(hock, a_gaskin, 1), stifle], feather)
    lay.ell(hip[0] + 1, hip[1] + 4, 8, 9, base)
    lay.capsule(hip, stifle, 10, base)
    lay.capsule(stifle, hock, 6.5, base)
    lay.capsule(hock, paw, 5, base)
    lay.ell(paw[0] + 1.8, paw[1] + 0.3, 3.6, 2.3, base)
    lay.clipped(lambda t: t.ell(hip[0] - 3, hip[1] + 7, 6, 8, shade))
    return lay


def tail(base, lift, wave=0):
    """Feathered plume; lift in degrees (0 = level, + = up)."""
    lay = Layer()
    pts = [base]
    for i, ln in enumerate((7, 14, 20)):
        pts.append(polar(base, 180 - lift * (0.5 + 0.25 * i) - wave * i * 0.5, ln))
    top = [polar(p, -90 - lift, 2.5) for p in pts]
    bottom = [polar(p, 90 - lift * 0.6, w) for p, w in zip(pts, (3, 7, 8, 4))]
    lay.blob(top + [polar(pts[-1], 180 - lift, 3)] + bottom[::-1], FUR)
    lay.clipped(lambda t: t.blob([polar(p, 90 - lift * 0.6, w) for p, w in zip(pts, (1, 3, 4, 1))]
                                 + bottom[::-1], GOLD))
    return lay


def torso(dy=0, pitch=0, pivot=(46, 54)):
    """Body and neck as one shape (no seam on the topline), with belly and chest feathering."""
    def tf(pts):
        return move(rot(pts, pitch, pivot), dy=dy)

    body = [(19, 51), (23, 44), (33, 42), (45, 43), (55, 41), (62, 38), (68, 40), (73, 46),
            (76, 52), (77, 57), (75, 61), (73, 65), (69, 68), (65, 66), (61, 68), (57, 65),
            (52, 66), (47, 63), (42, 64), (37, 61), (31, 62), (25, 60), (20, 57)]
    neck = [(60, 45), (61, 35), (64, 27), (70, 22), (76, 24), (80, 31), (80, 40), (77, 47), (68, 51)]
    lay = Layer()
    lay.blob(tf(body), FUR)
    lay.blob(tf(neck), FUR)
    lay.clipped(lambda t: t.blob(tf([(10, 59), (82, 57), (82, 75), (10, 75)]), SHADE))
    lay.clipped(lambda t: t.blob(tf([(25, 43), (60, 40), (60, 45), (25, 47)]), HI))
    return lay


def bandana(dy=0, pitch=0, pivot=(44, 54)):
    lay = Layer()
    lay.poly(move(rot([(66, 40), (78.5, 36.5), (77, 41), (72, 48)], pitch, pivot), dy=dy), RED)
    lay.clipped(lambda t: t.poly(move(rot([(71, 44), (80, 44), (72, 50)], pitch, pivot), dy=dy), RED_DK))
    return lay


HEAD_PIVOT = (71, 31)


def head_layers(dx=0, dy=0, tilt=0, mouth=0.0, eyes="open", tongue=True):
    """Upper head, ear and (optionally open) jaw. mouth: 0 closed .. 1 wide open."""
    def tf(pts):
        return move(rot(pts, tilt, HEAD_PIVOT), dx, dy)

    hinge = tf([(80, 28)])[0]
    jaw_angle = tilt + 22 * mouth

    inside = None
    if mouth > 0:
        inside = Layer()
        front_top = tf([(92, 27.5)])[0]
        front_bot = rot([(move([(92, 27.5)], dx, dy))[0]], 22 * mouth, hinge)[0]
        inside.poly([hinge, front_top, front_bot], MOUTH)
        if tongue:
            tx, ty = rot([(87 + dx, 30 + dy)], jaw_angle, hinge)[0]
            inside.ell(tx, ty + 1 + 2 * mouth, 3, 2.4 + 2 * mouth, TONGUE)

    jaw = Layer()
    jaw_pts = rot(move([(79, 26.5), (91.5, 27), (91, 30), (86, 31.5), (80, 31)], dx, dy),
                  jaw_angle, hinge)
    jaw.blob(jaw_pts, FUR)
    if tongue and mouth == 0:
        jaw = jaw  # mouth closed: tongue tucked in

    head = Layer()
    head.blob(tf([(66, 23), (67, 15), (72, 10), (79, 9), (84, 12), (86, 16), (91, 18),
                  (94.5, 21.5), (94.5, 25), (92.5, 27.5), (86, 28), (79, 28.5), (72, 29),
                  (68, 27)]), FUR)
    head.clipped(lambda t: t.ell(*tf([(89, 23)])[0], 6, 4.5, HI))
    head.clipped(lambda t: t.ell(*tf([(78, 27)])[0], 7, 3, SHADE))
    nx, ny = tf([(93.3, 22)])[0]
    head.ell(nx, ny, 2.3, 2.7, BLACK)

    ear = Layer()
    ear.blob(tf([(71.5, 12.5), (76.5, 13.5), (78.5, 18), (78, 24.5), (76, 30), (73, 32.5),
                 (70, 31), (69, 25), (69.5, 17.5)]), GOLD)
    ear.clipped(lambda t: t.blob(tf([(68, 26), (72, 26), (77, 28), (74, 35), (68, 34)]), GOLD_DK))

    def details(img):
        ex, ey = tf([(82, 17)])[0]
        ex, ey = round(ex), round(ey)
        if eyes == "open":
            # round, dark retriever eye with a catch-light and a soft brow above it
            for ox, oy in ((0, 0), (1, 0), (2, 0), (-1, 1), (0, 1), (1, 1), (2, 1), (0, 2), (1, 2)):
                put(img, ex + ox, ey + oy, BLACK)
            put(img, ex + 1, ey, SHINE)
            for ox in (-1, 0, 1, 2):
                put(img, ex + ox, ey - 2, SHADE)
        else:
            for ox in (-1, 0, 1, 2):
                put(img, ex + ox, ey + 1, BLACK)
        nx2, ny2 = tf([(93, 21)])[0]
        put(img, round(nx2), round(ny2), SHINE)

    return [inside, jaw, head, ear], details


# ---- poses -------------------------------------------------------------------------------------
def standing(bob=0, legs=None, tail_lift=30, tail_wave=0, mouth=0.6, tilt=0, head_dy=0,
             eyes="open", pitch=0):
    lf_near, lf_far, lh_near, lh_far = legs or ((100, 88), (96, 90), (60, 116, 92), (64, 114, 90))
    sh = (66, 55 + bob)
    hip = (31, 53 + bob)
    parts = [
        leg_front((sh[0] - 4, sh[1]), *lf_far, SHADE, DEEP, GOLD_DK),
        leg_hind((hip[0] - 3, hip[1]), *lh_far, SHADE, DEEP, GOLD_DK),
        tail((23, 47 + bob), tail_lift, tail_wave),
        torso(bob, pitch),
        bandana(bob, pitch),
        leg_hind(hip, *lh_near, FUR, SHADE, GOLD),
        leg_front(sh, *lf_near, FUR, SHADE, GOLD),
    ]
    heads, details = head_layers(dy=bob + head_dy, tilt=tilt, mouth=mouth, eyes=eyes)
    img = compose(parts + heads)
    details(img)
    return img


def stand_frames():
    return [standing()]


ANIMS = {
    "stand": (stand_frames, 200),
}


# ---- output ------------------------------------------------------------------------------------
def to_rgba(img, scale, bg=None):
    out = Image.new("RGBA", (N, N), bg or (0, 0, 0, 0))
    px = out.load()
    for i, v in enumerate(img):
        if v:
            px[i % N, i // N] = PALETTE[v] + (255,)
    return out.resize((N * scale, N * scale), Image.NEAREST)


def preview(name, frames, ms):
    prev = OUT / "preview"
    prev.mkdir(exist_ok=True)
    scale = 4
    sheet = Image.new("RGBA", (N * scale * len(frames), N * scale * 2), (0, 0, 0, 0))
    for i, f in enumerate(frames):
        sheet.paste(to_rgba(f, scale, (235, 235, 235, 255)), (i * N * scale, 0))
        sheet.paste(to_rgba(f, scale, (24, 30, 58, 255)), (i * N * scale, N * scale))  # device sky
    sheet.save(prev / f"retriever_{name}_sheet.png")
    big = [to_rgba(f, scale) for f in frames]
    big[0].save(prev / f"retriever_{name}.gif", save_all=True, append_images=big[1:],
                duration=ms, loop=0, disposal=2, transparency=0)


def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main(only):
    h = ["// Generated by tools/make_retriever.py - do not edit by hand.",
         "#pragma once", "#include <stdint.h>", "",
         f"constexpr int SPRITE_W = {N};", f"constexpr int SPRITE_H = {N};",
         f"constexpr int SPRITE_GROUND = {GROUND};  // row of the paw bottoms", "",
         "// Palette (RGB565); index 0 is transparent.",
         "const uint16_t DOG_PALETTE[] = {"
         + ", ".join("0x0000" if c is None else f"0x{rgb565(c):04X}" for c in PALETTE) + "};", ""]
    table = []
    for name, (fn, ms) in ANIMS.items():
        if only and name not in only:
            continue
        frames = fn()
        preview(name, frames, ms)
        print(f"{name}: {len(frames)} frames")
        h.append(f"const uint8_t DOG_{name.upper()}[{len(frames)}][{N * N}] = {{")
        for f in frames:
            h.append("  {" + ",".join(map(str, f)) + "},")
        h.append("};")
        table.append(f'  {{"{name.capitalize()}", &DOG_{name.upper()}[0][0], {len(frames)}, {ms}}},')
    if only:
        return  # preview-only run
    h += ["", "struct DogAnim { const char* name; const uint8_t* frames; uint8_t count; uint16_t frameMs; };",
          "const DogAnim DOG_ANIMS[] = {", *table, "};",
          "constexpr int DOG_ANIM_COUNT = sizeof(DOG_ANIMS) / sizeof(DOG_ANIMS[0]);", "",
          "// Index into DOG_ANIMS, so sketches can pick an animation by name.",
          "enum DogAnimId : uint8_t { " + ", ".join(f"ANIM_{n.upper()}" for n in ANIMS) + " };", ""]
    (OUT / "retriever_sprites.h").write_text("\n".join(h))
    print("wrote retriever_sprites.h")


if __name__ == "__main__":
    main(set(sys.argv[1:]))
