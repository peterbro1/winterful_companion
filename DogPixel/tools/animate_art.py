"""Animate the two hand-made retriever sprites in ../art (sit.png, trot.png) for the M5Dial.

python animate_art.py            -> writes ../art_sprites.h and ../preview/art_*
python animate_art.py masks      -> ../preview/art_masks.png (check how the parts are cut out)
python animate_art.py run sit    -> previews for just those animations

Nothing is redrawn: legs, tail and head are cut out of the artwork along hand-placed outlines,
swung about their joints with a pixel-art-safe rotation (8x nearest upscale, rotate, then a
majority vote back down, so pixels stay crisp and no new colours appear), and composited back.
Small face edits (blink, pant, bark, sleep) reuse colours sampled from the art itself.
"""
import math
import pathlib
import sys
from collections import Counter
from PIL import Image

ART = pathlib.Path(__file__).resolve().parent.parent / "art"
OUT = pathlib.Path(__file__).resolve().parent.parent
N = 64
UP = 8          # rotation supersampling


# ---- image helpers -----------------------------------------------------------------------------
def load(name):
    im = Image.open(ART / name).convert("RGBA")
    assert im.size == (N, N), im.size
    return [list(im.getpixel((x, y))) for y in range(N) for x in range(N)]


def blank():
    return [[0, 0, 0, 0] for _ in range(N * N)]


def get(img, x, y):
    return img[y * N + x] if 0 <= x < N and 0 <= y < N else [0, 0, 0, 0]


def inside(poly, x, y):
    """Point-in-polygon test on the pixel centre."""
    px, py, hit, j = x + 0.5, y + 0.5, False, len(poly) - 1
    for i in range(len(poly)):
        xi, yi = poly[i]
        xj, yj = poly[j]
        if (yi > py) != (yj > py) and px < (xj - xi) * (py - yi) / (yj - yi) + xi:
            hit = not hit
        j = i
    return hit


def cut(img, poly, joint=None, joint_r=0):
    """Split img into (part, rest) along a polygon. Pixels within joint_r of the joint stay in
    rest as well, so a swung part never opens a gap where it meets the body."""
    part, rest = blank(), [p[:] for p in img]
    for y in range(N):
        for x in range(N):
            k = y * N + x
            if img[k][3] and inside(poly, x, y):
                part[k] = img[k][:]
                if not joint or math.hypot(x - joint[0], y - joint[1]) > joint_r:
                    rest[k] = [0, 0, 0, 0]
    return part, rest


def over(dst, src):
    for k, p in enumerate(src):
        if p[3]:
            dst[k] = p[:]
    return dst


def shift(img, dx, dy):
    out = blank()
    for y in range(N):
        for x in range(N):
            p = img[y * N + x]
            if p[3] and 0 <= x + dx < N and 0 <= y + dy < N:
                out[(y + dy) * N + x + dx] = p[:]
    return out


def rotate(img, deg, pivot):
    """RotSprite-style rotation: upscale (nearest), rotate (nearest), majority-vote downsample."""
    if abs(deg) < 0.01:
        return [p[:] for p in img]
    im = Image.new("RGBA", (N, N))
    im.putdata([tuple(p) for p in img])
    big = im.resize((N * UP, N * UP), Image.NEAREST)
    cx, cy = (pivot[0] + 0.5) * UP, (pivot[1] + 0.5) * UP
    big = big.rotate(-deg, resample=Image.NEAREST, center=(cx, cy))  # +deg = clockwise on screen
    px = big.load()
    out = blank()
    for y in range(N):
        for x in range(N):
            votes, filled = Counter(), 0
            for sy in range(y * UP + 1, (y + 1) * UP, 2):
                for sx in range(x * UP + 1, (x + 1) * UP, 2):
                    c = px[sx, sy]
                    if c[3]:
                        votes[c] += 1
                        filled += 1
            # 16 samples per pixel: filled if at least half are covered, then the commonest colour
            # wins (the art has many near-identical shades, so no single shade may reach half)
            if filled >= 8:
                out[y * N + x] = list(votes.most_common(1)[0][0])
    return out


def fill_rows(img, x0, x1, y0, y1, color):
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            if img[y * N + x][3]:
                img[y * N + x] = list(color)


def put(img, pts, color):
    for x, y in pts:
        if 0 <= x < N and 0 <= y < N:
            img[y * N + x] = list(color)


# ---- the artwork's parts -----------------------------------------------------------------------
# Polygons are in pixel coordinates (vertices on pixel corners). Order matters: earlier wins.
TROT = {
    "tail": ([(0, 0), (18, 0), (18, 18), (14, 21), (11, 25), (6, 27), (0, 27)], (11, 23)),
    "ff":   ([(41, 44), (55, 44), (57, 48), (64, 53), (64, 61), (54, 61), (49, 55), (45, 51), (42, 48)], (46, 45)),
    "fn":   ([(28, 45), (41, 45), (42, 49), (45, 53), (51, 57), (51, 64), (38, 64), (35, 57), (30, 52), (28, 49)], (34, 46)),
    "hf":   ([(18, 42), (26, 42), (27, 48), (30, 51), (30, 57), (18, 57)], (22, 42)),
    "hn":   ([(0, 45), (13, 45), (13, 64), (0, 64)], (8, 45)),
}
SIT = {
    "tail": ([(4, 48), (15, 48), (15, 56), (21, 57), (22, 64), (4, 64)], (17, 58)),
    "head": ([(25, 0), (61, 0), (61, 24), (55, 25), (52, 24), (44, 25), (38, 25), (33, 24), (31, 17), (26, 14)], (40, 22)),
}
PART_COLORS = {"tail": (255, 160, 0), "ff": (0, 160, 255), "fn": (0, 220, 120),
               "hf": (180, 0, 255), "hn": (255, 0, 120), "head": (255, 220, 0)}


def split(img, parts, joint_r=0):
    rest, out = img, {}
    for name, (poly, pivot) in parts.items():
        out[name], rest = cut(rest, poly, pivot if name != "head" else None, joint_r)
    return out, rest


def masks_preview():
    sc = 8
    sheet = Image.new("RGBA", (N * sc * 2 + 16, N * sc), (40, 40, 48, 255))
    for i, (name, parts) in enumerate((("trot.png", TROT), ("sit.png", SIT))):
        img = load(name)
        pieces, rest = split(img, parts)
        tile = Image.new("RGBA", (N, N), (230, 230, 230, 255))
        for y in range(N):
            for x in range(N):
                p = rest[y * N + x]
                if p[3]:
                    tile.putpixel((x, y), tuple(p))
        for pname, pimg in pieces.items():
            tint = PART_COLORS[pname]
            for y in range(N):
                for x in range(N):
                    p = pimg[y * N + x]
                    if p[3]:
                        tile.putpixel((x, y), tuple((a + b) // 2 for a, b in zip(p[:3], tint)) + (255,))
        sheet.paste(tile.resize((N * sc, N * sc), Image.NEAREST), (i * (N * sc + 16), 0))
    (OUT / "preview").mkdir(exist_ok=True)
    sheet.save(OUT / "preview" / "art_masks.png")
    print("wrote preview/art_masks.png")


def lum(p):
    return 0.3 * p[0] + 0.59 * p[1] + 0.11 * p[2]


def is_pink(p):
    return p[3] and p[0] > 180 and p[1] < 175 and p[0] - p[2] > 30


# ---- trot-based animations ---------------------------------------------------------------------
TROT_IMG = load("trot.png")
TROT_PARTS, TROT_REST = split(TROT_IMG, TROT, joint_r=2.5)

# Per-leg swing: rotation (degrees, + = paw moves back) = sign * amp * (1 - cos 2pi*phase) / 2,
# so phase 0 is exactly the artwork. The leg that swings forward also lifts.
LEG_SWING = {"hn": (-2.0, 0.0), "fn": (-1.0, 0.0), "ff": (2.0, 0.5), "hf": (1.0, 0.5)}


def trot_frame(phase, amp, lift_px, bob, tail_deg):
    frame = blank()
    def leg(name):
        sign, lift_phase = LEG_SWING[name]
        poly, pivot = TROT[name]
        deg = sign * amp * (1 - math.cos(2 * math.pi * phase)) / 2
        swinging = math.sin(2 * math.pi * (phase - lift_phase))
        piece = rotate(TROT_PARTS[name], deg, pivot)
        return shift(piece, 0, bob - round(lift_px * max(0.0, swinging)))
    over(frame, leg("hf"))
    over(frame, leg("ff"))
    tail_pivot = TROT["tail"][1]
    over(frame, shift(rotate(TROT_PARTS["tail"], tail_deg, tail_pivot), 0, bob))
    over(frame, shift(TROT_REST, 0, bob))
    over(frame, leg("hn"))
    over(frame, leg("fn"))
    return frame


def run_frames():
    n = 6
    return [trot_frame(i / n, amp=13, lift_px=2, bob=-round(abs(math.sin(2 * math.pi * i / n))),
                       tail_deg=8 * math.sin(4 * math.pi * i / n)) for i in range(n)]


def walk_frames():
    n = 8
    return [trot_frame(i / n, amp=7, lift_px=1, bob=-(i % 4 == 1 or i % 4 == 2) * 0,
                       tail_deg=6 * math.sin(2 * math.pi * i / n)) for i in range(n)]


def wag_frames():
    return [trot_frame(0, amp=0, lift_px=0, bob=0, tail_deg=d) for d in (0, -14, -24, -14, 0, 10)]


# ---- sit-based animations ----------------------------------------------------------------------
SIT_IMG = load("sit.png")
FUR = get(SIT_IMG, 45, 8)          # cream between the eyes
CHIN = get(SIT_IMG, 45, 24)
OUTLINE = get(SIT_IMG, 40, 10)     # the lower-lid line
MOUTH_DARK = get(SIT_IMG, 50, 20)
TONGUE = get(SIT_IMG, 50, 21)
BLUE = [150, 205, 240, 255]


def sit_parts():
    parts, rest = split(SIT_IMG, SIT, joint_r=2.5)
    return parts["head"], parts["tail"], rest


def close_eyes(img, dy=0):
    # keep the lower-lid line (row 10), paint the open eye above it with fur
    for x0, x1 in ((40, 44), (48, 51)):
        for y in range(7 + dy, 10 + dy):
            for x in range(x0, x1 + 1):
                p = get(img, x, y)
                if p[3] and (lum(p) < 120 or lum(p) > 250):
                    img[y * N + x] = FUR[:]


def tongue_out(img, extra, dy=0):
    """Lengthen the tongue by `extra` rows (pushes the chin line down with it)."""
    for x in range(46, 54):
        ys = [y for y in range(18 + dy, 26 + dy) if is_pink(get(img, x, y))]
        if not ys:
            continue
        bottom = max(ys)
        line = get(img, x, bottom + 1)
        for k in range(1, extra + 1):
            img[(bottom + k) * N + x] = get(img, x, bottom)[:]
        if line[3] and lum(line) < 90:
            img[(bottom + extra + 1) * N + x] = line[:]


def close_mouth(img, dy=0):
    for y in range(20 + dy, 24 + dy):
        for x in range(44, 55):
            p = get(img, x, y)
            if is_pink(p) or (p[3] and p[0] > 110 and p[1] < 70):
                img[y * N + x] = CHIN[:]


def open_wide(img, dy=0):
    """Bark: drop the jaw two rows; the gap is mouth with the tongue at the front."""
    tongue_out(img, 2, dy)
    for y in range(20 + dy, 23 + dy):
        for x in (47, 48):
            if is_pink(get(img, x, y)):
                img[y * N + x] = MOUTH_DARK[:]


def head_moved(head, dy):
    """Move the head; moving up stretches the neck by repeating its bottom row (no seam)."""
    out = shift(head, 0, dy)
    if dy < 0:
        for k in range(dy, 0):
            under = shift(head, 0, k + 1)
            for i, p in enumerate(under):
                if p[3] and not out[i][3]:
                    out[i] = p[:]
    return out


def breathe(img, seam):
    """Lift everything above the seam row by one (it repeats once), the classic idle breath."""
    out = [p[:] for p in img]
    for y in range(0, seam):
        for x in range(N):
            out[y * N + x] = get(img, x, y + 1)[:] if y < seam - 1 else get(img, x, y)[:]
    return out


def zzz(img, count):
    glyph = ["ooo", ".o.", "o..", "ooo"]
    for i in range(count):
        x0, y0 = (58, 60, 61)[i], (8, 4, 0)[i]   # clear of the head's right edge, rising
        for dy, row in enumerate(glyph):
            for dx, ch in enumerate(row):
                if ch == "o" and 0 <= y0 + dy < N and x0 + dx < N:
                    img[(y0 + dy) * N + x0 + dx] = BLUE[:]


def woof(img, level, dy=0):
    lines = [[(58, 12), (59, 11)], [(58, 17), (59, 18)], [(60, 14), (61, 14), (62, 14)],
             [(61, 10), (62, 9)], [(61, 19), (62, 20)]]
    for seg in lines[: 2 if level == 1 else 5]:
        put(img, [(x, y + dy) for x, y in seg], BLUE)


def sit_frame(head_dy=0, tail_deg=0, breath=False, eyes_closed=False, tongue=0,
              mouth="pant", z=0, woof_level=0):
    head, tail, rest = sit_parts()
    head = head_moved(head, head_dy)
    frame = blank()
    over(frame, rotate(tail, tail_deg, SIT["tail"][1]))
    over(frame, rest)
    over(frame, head)
    if breath:
        frame = breathe(frame, 44)
    face_dy = head_dy - (1 if breath else 0)
    if eyes_closed:
        close_eyes(frame, face_dy)
    if mouth == "closed":
        close_mouth(frame, face_dy)
    elif mouth == "wide":
        open_wide(frame, face_dy)
    elif tongue:
        tongue_out(frame, tongue, face_dy)
    if z:
        zzz(frame, z)
    if woof_level:
        woof(frame, woof_level, face_dy)
    return frame


def sit_frames():
    return [sit_frame(tail_deg=t, breath=b, eyes_closed=e, tongue=g) for t, b, e, g in [
        (0, False, False, 0), (-4, False, False, 1), (-7, True, False, 1), (-4, True, False, 0),
        (0, True, False, 0), (4, False, False, 1), (6, False, True, 1), (3, False, False, 0)]]


def sleep_frames():
    return [sit_frame(head_dy=2, breath=b, eyes_closed=True, mouth="closed", z=z) for b, z in [
        (False, 0), (False, 1), (True, 1), (True, 2), (True, 2), (False, 3), (False, 3), (False, 0)]]


def bark_frames():
    return [sit_frame(), sit_frame(head_dy=-1, mouth="wide", woof_level=1),
            sit_frame(head_dy=-2, mouth="wide", woof_level=2), sit_frame(head_dy=-1)]


ANIMS = {
    "run":   (run_frames, 90),
    "walk":  (walk_frames, 140),
    "sit":   (sit_frames, 180),
    "wag":   (wag_frames, 90),
    "sleep": (sleep_frames, 380),
    "bark":  (bark_frames, 130),
}


# ---- palette + output --------------------------------------------------------------------------
def build_palette(all_frames, colors=120):
    opaque = [tuple(p[:3]) for f in all_frames for p in f if p[3]]
    strip = Image.new("RGB", (len(opaque), 1))
    strip.putdata(opaque)
    q = strip.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[: 3 * colors]
    return [tuple(pal[i:i + 3]) for i in range(0, len(pal), 3)]


def index_frame(frame, palette, cache):
    out = []
    for p in frame:
        if not p[3]:
            out.append(0)
            continue
        c = tuple(p[:3])
        if c not in cache:
            cache[c] = 1 + min(range(len(palette)),
                               key=lambda i: sum((a - b) ** 2 for a, b in zip(c, palette[i])))
        out.append(cache[c])
    return out


def to_image(frame, scale, bg):
    im = Image.new("RGBA", (N, N), bg)
    for k, p in enumerate(frame):
        if p[3]:
            im.putpixel((k % N, k // N), tuple(p[:3]) + (255,))
    return im.resize((N * scale, N * scale), Image.NEAREST)


def preview(name, frames, ms):
    sc = 5
    sheet = Image.new("RGBA", (N * sc * len(frames), N * sc), (24, 30, 58, 255))
    for i, f in enumerate(frames):
        sheet.paste(to_image(f, sc, (24, 30, 58, 255)), (i * N * sc, 0))
    sheet.save(OUT / "preview" / f"art_{name}_sheet.png")
    gif = [to_image(f, sc, (24, 30, 58, 255)) for f in frames]
    gif[0].save(OUT / "preview" / f"art_{name}.gif", save_all=True, append_images=gif[1:], duration=ms, loop=0)


def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main(only):
    (OUT / "preview").mkdir(exist_ok=True)
    rendered = {}
    for name, (fn, ms) in ANIMS.items():
        if only and name not in only:
            continue
        rendered[name] = (fn(), ms)
        preview(name, *rendered[name])
        print(f"{name}: {len(rendered[name][0])} frames")
    if only:
        return
    palette = build_palette([f for frames, _ in rendered.values() for f in frames])
    cache = {}
    h = ["// Generated by tools/animate_art.py from art/sit.png + art/trot.png - do not edit by hand.",
         "#pragma once", "#include <stdint.h>", "",
         f"constexpr int SPRITE_W = {N};", f"constexpr int SPRITE_H = {N};",
         "constexpr int SPRITE_GROUND = 62;  // row of the paw bottoms", "",
         "// Palette (RGB565); index 0 is transparent.",
         "const uint16_t DOG_PALETTE[] = {0x0000, "
         + ", ".join(f"0x{rgb565(c):04X}" for c in palette) + "};", ""]
    table = []
    for name, (frames, ms) in rendered.items():
        h.append(f"const uint8_t DOG_{name.upper()}[{len(frames)}][{N * N}] = {{")
        h += ["  {" + ",".join(map(str, index_frame(f, palette, cache))) + "}," for f in frames]
        h.append("};")
        table.append(f'  {{"{name.capitalize()}", &DOG_{name.upper()}[0][0], {len(frames)}, {ms}}},')
    h += ["", "struct DogAnim { const char* name; const uint8_t* frames; uint8_t count; uint16_t frameMs; };",
          "const DogAnim DOG_ANIMS[] = {", *table, "};",
          "constexpr int DOG_ANIM_COUNT = sizeof(DOG_ANIMS) / sizeof(DOG_ANIMS[0]);", "",
          "// Index into DOG_ANIMS, so sketches can pick an animation by name.",
          "enum DogAnimId : uint8_t { " + ", ".join(f"ANIM_{n.upper()}" for n in ANIMS) + " };", ""]
    (OUT / "art_sprites.h").write_text("\n".join(h))
    print(f"wrote art_sprites.h ({len(palette)} colours)")


if __name__ == "__main__":
    if sys.argv[1:] == ["masks"]:
        masks_preview()
    else:
        main(set(sys.argv[1:]))
