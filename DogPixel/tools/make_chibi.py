"""Generate a cute chibi English cream golden retriever as pixel art (80x80 grid, facing right).

python make_chibi.py             -> writes ../chibi_sprites.h and ../preview/chibi_*
python make_chibi.py stand sit   -> previews for just those poses (fast iteration)

How it is drawn (the things that make it read as pixel art rather than cut-out shapes):
  * every body part is a smooth spline shape drawn at 4x and reduced by majority vote per pixel;
  * each part is lit from the top-left using its OWN silhouette (rim highlight, underside shade),
    and darkened where a part in front of it touches it, which separates overlapping fur softly;
  * only the outside of the whole dog gets an outline, lighter along the top edges.
"""
import math
import pathlib
import sys
from PIL import Image, ImageDraw

N = 80          # sprite grid
S = 4           # supersampling
GROUND = 76     # paw-bottom row
OUT = pathlib.Path(__file__).resolve().parent.parent

# ---- palette -----------------------------------------------------------------------------------
COLORS = {}
PALETTE = [None]


def col(name, rgb):
    COLORS[name] = len(PALETTE)
    PALETTE.append(rgb)


for name, rgb in [
    ("outline", (104, 78, 66)), ("outline_soft", (156, 128, 110)),
    ("fur0", (255, 255, 251)), ("fur1", (250, 243, 230)), ("fur2", (235, 221, 198)), ("fur3", (212, 192, 162)),
    ("far0", (236, 223, 202)), ("far1", (222, 205, 178)), ("far2", (205, 184, 152)), ("far3", (184, 160, 128)),
    ("gold0", (247, 224, 172)), ("gold1", (237, 203, 146)), ("gold2", (219, 177, 116)), ("gold3", (194, 148, 90)),
    ("red0", (234, 90, 80)), ("red1", (206, 54, 48)), ("red2", (164, 38, 38)), ("red3", (130, 28, 30)),
    ("tag0", (255, 226, 120)), ("tag1", (242, 192, 72)), ("tag2", (204, 150, 42)), ("tag3", (170, 120, 30)),
    ("black", (40, 31, 31)), ("shine", (255, 255, 255)), ("glint", (120, 100, 96)),
    ("blush", (247, 176, 172)), ("tongue", (238, 112, 128)), ("mouth", (130, 52, 60)),
    ("shadow", (24, 44, 32)), ("zzz", (150, 205, 240)),
]:
    col(name, rgb)

RAMPS = {k: [COLORS[f"{k}{i}"] for i in range(4)] for k in ("fur", "far", "gold", "red", "tag")}


# ---- geometry ----------------------------------------------------------------------------------
def smooth(pts, steps=6):
    out, n = [], len(pts)
    for i in range(n):
        p0, p1, p2, p3 = pts[(i - 1) % n], pts[i], pts[(i + 1) % n], pts[(i + 2) % n]
        for s in range(steps):
            t = s / steps
            out.append(tuple(
                0.5 * (2 * p1[k] + (p2[k] - p0[k]) * t
                       + (2 * p0[k] - 5 * p1[k] + 4 * p2[k] - p3[k]) * t * t
                       + (3 * p1[k] - p0[k] - 3 * p2[k] + p3[k]) * t ** 3) for k in (0, 1)))
    return out


class Tf:
    """Rotate about a pivot, then translate."""

    def __init__(self, dx=0.0, dy=0.0, deg=0.0, pivot=(0, 0), parent=None):
        self.dx, self.dy, self.deg, self.pivot, self.parent = dx, dy, deg, pivot, parent

    def __call__(self, p):
        a = math.radians(self.deg)
        px, py = self.pivot
        x, y = p
        q = (px + (x - px) * math.cos(a) - (y - py) * math.sin(a) + self.dx,
             py + (x - px) * math.sin(a) + (y - py) * math.cos(a) + self.dy)
        return self.parent(q) if self.parent else q

    def pts(self, pts):
        return [self(p) for p in pts]


IDENT = Tf()


# ---- parts -------------------------------------------------------------------------------------
class Part:
    """One body part: a hi-res mask plus how to colour it."""

    def __init__(self, ramp=None, flat=None, lit=True, casts=True):
        self.im = Image.new("L", (N * S, N * S), 0)
        self.d = ImageDraw.Draw(self.im)
        self.ramp, self.flat, self.lit, self.casts = ramp, flat, lit, casts

    def blob(self, pts):
        self.d.polygon([(x * S, y * S) for x, y in smooth(pts)], fill=255)
        return self

    def ell(self, c, rx, ry):
        x, y = c
        self.d.ellipse([(x - rx) * S, (y - ry) * S, (x + rx) * S, (y + ry) * S], fill=255)
        return self

    def capsule(self, a, b, w):
        self.d.line([(a[0] * S, a[1] * S), (b[0] * S, b[1] * S)], fill=255, width=round(w * S))
        for p in (a, b):
            self.ell(p, w / 2, w / 2)
        return self


def render(parts, details=(), shadow=None):
    """parts back-to-front -> N*N list of palette indices."""
    ids = Image.new("L", (N * S, N * S), 0)
    for i, part in enumerate(parts, start=1):
        ids.paste(i, (0, 0), part.im)
    empty = ids.point(lambda v: 255 if v == 0 else 0).reduce(S).get_flattened_data()
    hist = ids.histogram()
    cover = {i: ids.point(lambda v, i=i: 255 if v == i else 0).reduce(S).get_flattened_data()
             for i in range(1, len(parts) + 1) if hist[i]}
    vis = [0] * (N * N)
    for k in range(N * N):
        if empty[k] < 128 and cover:
            vis[k] = max(cover, key=lambda i: cover[i][k])

    def full_mask(part):
        return [v >= 128 for v in part.im.reduce(S).get_flattened_data()]

    masks = {i: full_mask(parts[i - 1]) for i in cover}

    def inside(m, x, y):
        return 0 <= x < N and 0 <= y < N and m[y * N + x]

    img = [0] * (N * N)
    for k, pid in enumerate(vis):
        if not pid:
            continue
        part = parts[pid - 1]
        if part.flat is not None:
            img[k] = part.flat
            continue
        x, y = k % N, k // N
        m = masks[pid]
        level = 1
        if part.lit:
            if not inside(m, x, y - 1) or not inside(m, x - 1, y - 1):
                level = 0                                   # top-left rim catches the light
            if not inside(m, x + 1, y + 2) or not inside(m, x, y + 2):
                level = 2                                   # underside turns away
            if not inside(m, x, y + 1) and not inside(m, x + 1, y):
                level = 3
        # contact shade: a part in front of this one touches it
        for nx, ny in ((x, y - 1), (x - 1, y), (x + 1, y), (x, y + 1), (x - 1, y - 1), (x + 1, y - 1)):
            if 0 <= nx < N and 0 <= ny < N and vis[ny * N + nx] > pid and parts[vis[ny * N + nx] - 1].casts:
                level = max(level, 2)
                break
        img[k] = part.ramp[level]

    # outline only the outside of the whole dog; top edges get the softer line
    solid = [v != 0 for v in img]
    for y in range(N):
        for x in range(N):
            k = y * N + x
            if solid[k]:
                continue
            nb = [(x, y + 1), (x, y - 1), (x + 1, y), (x - 1, y)]
            if any(0 <= a < N and 0 <= b < N and solid[b * N + a] for a, b in nb):
                below = y + 1 < N and solid[k + N]
                above = y > 0 and solid[k - N]
                img[k] = COLORS["outline_soft"] if below and not above else COLORS["outline"]

    for fn in details:
        fn(img)

    if shadow:
        cx, cy, rx, ry = shadow
        for y in range(N):
            for x in range(N):
                if img[y * N + x] == 0 and ((x + 0.5 - cx) / rx) ** 2 + ((y + 0.5 - cy) / ry) ** 2 <= 1:
                    img[y * N + x] = COLORS["shadow"]
    return img


def stamp(img, x0, y0, rows, key):
    """rows: strings; each char maps through key to a colour name ('.' = leave)."""
    for dy, row in enumerate(rows):
        for dx, ch in enumerate(row):
            if ch in key:
                x, y = round(x0) + dx, round(y0) + dy
                if 0 <= x < N and 0 <= y < N:
                    img[y * N + x] = COLORS[key[ch]]


EYE_KEY = {"B": "black", "S": "shine", "g": "glint", "o": "outline", "p": "blush"}
EYES = {
    "open": ([".BBB.", "BSSBB", "BSBBB", "BBBBB", "BBBgB", ".BBB."], [".BB.", "BSBB", "BBBB", "BBBB", "BBgB", ".BB."]),
    "happy": ([".....", ".....", ".ooo.", "o...o", ".....", "....."], ["....", "....", ".oo.", "o..o", "....", "...."]),
    "closed": ([".....", ".....", ".....", "o...o", ".ooo.", "....."], ["....", "....", "....", "o..o", ".oo.", "...."]),
}
MOUTHS = {
    "smile": ["o.o", ".o."],
    "pant": ["omo", ".t.", ".t."],
    "bark": ["ommo", "mttm", ".tt."],
    "closed": [".o.", "..."],
}
MOUTH_KEY = {"o": "outline", "m": "mouth", "t": "tongue"}


# ---- the dog -----------------------------------------------------------------------------------
def head_group(t, ears_up=0, eyes="open", mouth="smile"):
    """Returns (parts_behind_head, head_parts, detail_fn); t places the head."""
    far_ear = Part(RAMPS["gold"]).blob(t.pts(
        Tf(deg=-ears_up * 0.6, pivot=(64, 13)).pts([(61, 12), (67, 9), (72, 13), (72, 21), (68, 26), (64, 20)])))
    head = Part(RAMPS["fur"]).blob(t.pts([
        (34, 27), (36, 18), (43, 11), (52, 9), (61, 10), (67, 15), (70, 22), (70, 30),
        (67, 38), (61, 43), (52, 45), (43, 43), (37, 37)]))
    muzzle = Part(RAMPS["fur"]).blob(t.pts([
        (56, 34), (61, 30), (68, 30), (73, 33), (74, 38), (70, 42), (63, 43), (57, 40)]))
    nose = Part(flat=COLORS["black"]).blob(t.pts([(68.5, 31), (72.5, 30.5), (74, 33), (72.5, 35.5), (69.5, 35)]))
    near_ear = Part(RAMPS["gold"]).blob(t.pts(Tf(deg=ears_up, pivot=(40, 15)).pts([
        (36, 15), (42, 12), (45, 18), (44, 28), (41, 37), (36, 41), (31, 38), (30, 29), (32, 21)])))

    def details(img):
        e1, e2 = EYES[eyes]
        x1, y1 = t((43.5, 21))
        x2, y2 = t((58, 20))
        stamp(img, x1, y1, e1, EYE_KEY)
        stamp(img, x2, y2, e2, EYE_KEY)
        if eyes != "closed":
            bx, by = t((43, 28))
            stamp(img, bx, by, ["pp"], EYE_KEY)
            bx, by = t((58, 27))
            stamp(img, bx, by, ["p"], EYE_KEY)
        nx, ny = t((70, 31))
        stamp(img, nx, ny, ["S"], EYE_KEY)
        mx, my = t((67, 36))
        stamp(img, mx, my, MOUTHS[mouth], MOUTH_KEY)

    return [far_ear], [head, muzzle, nose, near_ear], details


def standing(body_dy=0, body_deg=0, head_dx=0, head_dy=0, head_deg=0, ears_up=0,
             tail_deg=0, legs=None, eyes="open", mouth="smile"):
    """legs: {name: (paw_dx, lift)} for fn (front near), ff, hn, hf."""
    legs = legs or {}
    body = Tf(dy=body_dy, deg=body_deg, pivot=(33, 56))
    head = Tf(dx=head_dx, dy=head_dy, deg=head_deg, pivot=(50, 42), parent=body)

    def leg(name, top, paw_x, width, ramp):
        dx, lift = legs.get(name, (0, 0))
        a = body(top)
        p = (paw_x + dx, GROUND - 2.6 - lift)
        part = Part(ramp).capsule(a, p, width)
        part.ell((p[0] + 1.2, p[1] + 0.2), width / 2 + 0.9, 2.7)
        return part

    tail = Part(RAMPS["fur"]).blob(body.pts(Tf(deg=tail_deg, pivot=(17, 49)).pts([
        (18, 51), (12, 47), (7, 40), (5, 31), (9, 26), (12, 32), (15, 39), (21, 45)])))
    tail_tip = Part(RAMPS["gold"]).blob(body.pts(Tf(deg=tail_deg, pivot=(17, 49)).pts([
        (7, 37), (4, 31), (7, 25), (11, 27), (10, 33)])))
    torso = Part(RAMPS["fur"]).blob(body.pts([
        (15, 51), (17.5, 43), (26, 38), (38, 37), (49, 40), (55, 47), (55, 57), (50, 64),
        (38, 66), (26, 65), (17.5, 60)]))
    chest = Part(RAMPS["fur"]).blob(body.pts([
        (44, 44), (53, 42), (58, 49), (58, 57), (55, 63), (52, 61), (49, 65), (46, 60), (43, 53)]))
    collar = Part(RAMPS["red"]).blob(body.pts([(41, 41), (57, 38), (59, 43), (43, 47)]))
    tag = Part(RAMPS["tag"]).ell(body((53, 47.5)), 2.4, 2.4)

    behind_head, head_parts, head_details = head_group(head, ears_up, eyes, mouth)
    parts = [
        leg("ff", (46, 58), 46, 7, RAMPS["far"]),
        leg("hf", (18, 58), 16, 7, RAMPS["far"]),
        tail, tail_tip, torso,
        *behind_head,
        chest, collar, tag,
        leg("hn", (23, 57), 23, 9, RAMPS["fur"]),
        Part(RAMPS["fur"], casts=False).ell(body((23, 57)), 8, 7.5),   # haunch: shaped by light only
        leg("fn", (52, 59), 53, 8, RAMPS["fur"]),
        *head_parts,
    ]
    return render(parts, [head_details], shadow=(36, GROUND + 1, 24, 2.4))


def sitting(body_dy=0, head_dx=0, head_dy=0, head_deg=0, ears_up=0, tail_deg=0,
            eyes="open", mouth="smile"):
    body = Tf(dy=body_dy, pivot=(33, 60))
    head = Tf(dx=head_dx, dy=head_dy - 1, deg=head_deg, pivot=(50, 42), parent=body)
    paw_y = GROUND - 2.6

    def front_leg(top, paw_x, width, ramp):
        part = Part(ramp).capsule(body(top), (paw_x, paw_y), width)
        return part.ell((paw_x + 1.2, paw_y + 0.2), width / 2 + 0.9, 2.7)

    tail_t = Tf(deg=tail_deg, pivot=(18, 72))
    tail = Part(RAMPS["fur"]).blob(tail_t.pts([(19, 70), (12, 69), (6, 70), (3, 73), (6, 76.5), (18, 76)]))
    tail_tip = Part(RAMPS["gold"]).blob(tail_t.pts([(5, 70.5), (2, 73), (4, 76.5), (8, 76), (8, 72)]))
    torso = Part(RAMPS["fur"]).blob(body.pts([
        (16, 72), (15, 62), (19, 52), (27, 44), (38, 40), (49, 41), (55, 47), (56, 57),
        (53, 66), (46, 72), (30, 75), (20, 75.5)]))
    chest = Part(RAMPS["fur"]).blob(body.pts([
        (44, 44), (53, 42), (58, 49), (58, 57), (55, 64), (52, 62), (49, 66), (46, 61), (43, 53)]))
    collar = Part(RAMPS["red"]).blob(body.pts([(41, 41), (57, 38), (59, 43), (43, 47)]))
    tag = Part(RAMPS["tag"]).ell(body((53, 47.5)), 2.4, 2.4)
    far_paw = Part(RAMPS["far"]).capsule((34, paw_y + 0.3), (42, paw_y + 0.3), 5).ell((43, paw_y + 0.5), 3.2, 2.5)
    haunch = Part(RAMPS["fur"]).ell(body((25, 66)), 10.5, 9.5)
    hind_paw = Part(RAMPS["fur"]).capsule((27, paw_y + 0.4), (36, paw_y + 0.4), 6).ell((37.5, paw_y + 0.5), 3.6, 2.7)

    behind_head, head_parts, head_details = head_group(head, ears_up, eyes, mouth)
    parts = [
        front_leg((46, 58), 46, 7, RAMPS["far"]),
        far_paw, tail, tail_tip, torso,
        *behind_head,
        chest, collar, tag,
        haunch, hind_paw,
        front_leg((52, 59), 53, 8, RAMPS["fur"]),
        *head_parts,
    ]
    return render(parts, [head_details], shadow=(30, GROUND + 1, 26, 2.4))


def stand_frames():
    return [standing()]


def sit_frames():
    return [sitting(), sitting(tail_deg=-18, eyes="happy", mouth="pant")]


ANIMS = {
    "stand": (stand_frames, 200),
    "sit": (sit_frames, 200),
}


# ---- output ------------------------------------------------------------------------------------
def to_rgba(img, scale, bg):
    out = Image.new("RGBA", (N, N), bg)
    px = out.load()
    for i, v in enumerate(img):
        if v:
            px[i % N, i // N] = PALETTE[v] + (255,)
    return out.resize((N * scale, N * scale), Image.NEAREST)


def preview(name, frames, ms):
    prev = OUT / "preview"
    prev.mkdir(exist_ok=True)
    sc = 5
    sheet = Image.new("RGBA", (N * sc * len(frames), N * sc * 2))
    for i, f in enumerate(frames):
        sheet.paste(to_rgba(f, sc, (232, 232, 232, 255)), (i * N * sc, 0))
        sheet.paste(to_rgba(f, sc, (24, 30, 58, 255)), (i * N * sc, N * sc))
    sheet.save(prev / f"chibi_{name}_sheet.png")
    big = [to_rgba(f, sc, (24, 30, 58, 255)) for f in frames]
    big[0].save(prev / f"chibi_{name}.gif", save_all=True, append_images=big[1:], duration=ms, loop=0)


def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main(only):
    h = ["// Generated by tools/make_chibi.py - do not edit by hand.",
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
        h += ["  {" + ",".join(map(str, f)) + "}," for f in frames]
        h.append("};")
        table.append(f'  {{"{name.capitalize()}", &DOG_{name.upper()}[0][0], {len(frames)}, {ms}}},')
    if only:
        return
    h += ["", "struct DogAnim { const char* name; const uint8_t* frames; uint8_t count; uint16_t frameMs; };",
          "const DogAnim DOG_ANIMS[] = {", *table, "};",
          "constexpr int DOG_ANIM_COUNT = sizeof(DOG_ANIMS) / sizeof(DOG_ANIMS[0]);", "",
          "// Index into DOG_ANIMS, so sketches can pick an animation by name.",
          "enum DogAnimId : uint8_t { " + ", ".join(f"ANIM_{n.upper()}" for n in ANIMS) + " };", ""]
    (OUT / "chibi_sprites.h").write_text("\n".join(h))
    print("wrote chibi_sprites.h")


if __name__ == "__main__":
    main(set(sys.argv[1:]))
