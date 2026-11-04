"""Generate pixel-art Winter (big fluffy white retriever) on a 64x64 grid.

python make_dog.py   -> writes ../dog_sprites.h and ../preview/*.gif|_sheet.png

Everything is drawn directly in 64x64 pixel coordinates, facing right.
A dark outline is added automatically around the finished shapes.
"""
import pathlib
from PIL import Image, ImageDraw

W = H = 64
PREVIEW_SCALE = 6
OUT = pathlib.Path(__file__).resolve().parent.parent

PALETTE = [
    None,
    (78, 66, 62),     # 1 outline
    (255, 253, 246),  # 2 white fur
    (234, 226, 210),  # 3 shaded fur
    (244, 232, 210),  # 4 ears
    (28, 22, 22),     # 5 nose / eyes
    (238, 110, 124),  # 6 tongue
    (222, 70, 52),    # 7 bandana
    (255, 236, 220),  # 8 eye shine
    (130, 205, 235),  # 9 zzz
]
OUTLINE, FUR, SHADE, EAR, NOSE, TONGUE, BANDANA, DOT, ZZZ = range(1, 10)
GROUND = 56


def new():
    return Image.new("P", (W, H), 0)


def outline(img):
    px = img.load()
    edge = []
    for y in range(H):
        for x in range(W):
            if px[x, y]:
                continue
            for ox, oy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                nx, ny = x + ox, y + oy
                if 0 <= nx < W and 0 <= ny < H and px[nx, ny] not in (0, OUTLINE, ZZZ):
                    edge.append((x, y))
                    break
    for p in edge:
        px[p] = OUTLINE
    return img


def overlay(base, layer):
    base.paste(layer, (0, 0), layer.point(lambda v: 255 if v else 0, "L"))


def part(draw_fn):
    """Draw one shape on its own layer and outline it, so overlapping parts stay distinct."""
    img = new()
    draw_fn(ImageDraw.Draw(img))
    return outline(img)


def leg(d, hip, knee, foot, col, w=5):
    d.line([hip, knee, foot], fill=col, width=w)
    d.line([foot, (foot[0] + 3, foot[1])], fill=col, width=w - 1)


def tail_plume(d, base, tip, col):
    d.line([base, tip], fill=col, width=7)
    d.ellipse([tip[0] - 4, tip[1] - 3, tip[0] + 4, tip[1] + 3], fill=col)


def head(dx=0, dy=0, mouth_open=True, eyes_closed=False, scarf=True):
    layer = new()
    d = ImageDraw.Draw(layer)
    x, y = dx, dy
    d.ellipse([x + 40, y + 12, x + 60, y + 32], fill=FUR)         # skull
    d.ellipse([x + 50, y + 22, x + 63, y + 36], fill=FUR)         # broad muzzle
    d.ellipse([x + 35, y + 18, x + 47, y + 40], fill=EAR)         # floppy ear
    d.ellipse([x + 60, y + 22, x + 63, y + 27], fill=NOSE)        # nose
    if eyes_closed:
        d.line([(x + 49, y + 22), (x + 53, y + 22)], fill=NOSE, width=2)
    else:
        d.ellipse([x + 49, y + 20, x + 52, y + 24], fill=NOSE)
        d.point((x + 50, y + 20), fill=DOT)
    if mouth_open:
        d.ellipse([x + 55, y + 32, x + 62, y + 41], fill=TONGUE)
    if scarf:
        d.polygon([(x + 42, y + 33), (x + 55, y + 33), (x + 49, y + 42)], fill=BANDANA)
        d.point((x + 47, y + 36), fill=DOT)
    return outline(layer)


def stand_body(d, bob=0):
    d.ellipse([14, 30 + bob, 50, 50 + bob], fill=FUR)                 # barrel chest + rump
    d.ellipse([18, 40 + bob, 42, 52 + bob], fill=SHADE)               # shaded belly


def dog_stand(bob=0, tail_lift=0, mouth_open=True, legs=None, head_dy=0):
    fn, ff, rn, rf = legs or ((0, 0), (0, 0), (0, 0), (0, 0))
    img = new()
    d = ImageDraw.Draw(img)
    # far legs (shaded)
    leg(d, (42, 46 + bob), (44 + ff[0], 52 + bob - ff[1]), (46 + ff[0], GROUND - ff[1]), SHADE)
    leg(d, (20, 46 + bob), (18 + rf[0], 52 + bob - rf[1]), (16 + rf[0], GROUND - rf[1]), SHADE)
    tail_plume(d, (16, 36 + bob), (6, 18 + bob + tail_lift), FUR)
    outline(img)
    overlay(img, part(lambda dd: stand_body(dd, bob)))
    near = new()
    nd = ImageDraw.Draw(near)
    leg(nd, (40, 46 + bob), (42 + fn[0], 52 + bob - fn[1]), (44 + fn[0], GROUND - fn[1]), FUR)
    leg(nd, (22, 46 + bob), (20 + rn[0], 52 + bob - rn[1]), (18 + rn[0], GROUND - rn[1]), FUR)
    overlay(img, outline(near))
    overlay(img, head(-8, bob + head_dy, mouth_open=mouth_open))
    return img


GALLOP = [
    (((8, 2), (6, 0), (-8, 2), (-6, 1)), -1),
    (((5, 0), (7, 2), (-5, 4), (-7, 3)), 0),
    (((0, 0), (2, 1), (0, 6), (-2, 4)), 0),
    (((-5, 3), (-3, 1), (5, 2), (3, 3)), 1),
    (((-2, 5), (-4, 4), (3, 0), (5, 0)), 0),
    (((5, 5), (3, 4), (-4, 0), (-2, 0)), -1),
]


def run_frames():
    return [dog_stand(bob=bob, tail_lift=i % 2, legs=legs) for i, (legs, bob) in enumerate(GALLOP)]


def walk_frames():
    # Same leg cycle as the gallop at half the stride, with a gentler bob.
    return [dog_stand(bob=max(bob, -1) if i % 3 == 0 else 0, tail_lift=-(i % 3),
                      legs=tuple((int(x / 2), int(y / 2)) for x, y in legs))
            for i, (legs, bob) in enumerate(GALLOP)]


def wag_frames():
    return [dog_stand(tail_lift=t) for t in [0, -2, -4, -2, 0, 2]]


def bark_frames():
    # Head pops up as the mouth opens; "woof" lines in front of the nose.
    out = []
    for mouth, lines, lift in [(False, 0, 0), (True, 1, -1), (True, 2, -2), (False, 0, 0)]:
        img = dog_stand(mouth_open=mouth, tail_lift=-2, head_dy=lift)
        d = ImageDraw.Draw(img)
        y = 30 + lift
        if lines >= 1:
            d.line([(57, y - 2), (59, y - 4)], fill=ZZZ)
            d.line([(57, y + 2), (59, y + 4)], fill=ZZZ)
        if lines >= 2:
            d.line([(60, y), (63, y)], fill=ZZZ)
            d.line([(60, y - 5), (62, y - 7)], fill=ZZZ)
            d.line([(60, y + 5), (62, y + 7)], fill=ZZZ)
        out.append(img)
    return out


def sit_frames():
    out = []
    for i, (tx, ty) in enumerate([(0, 0), (3, -2), (6, -3), (3, -2), (0, 0), (-2, 1)]):
        def tail(d):
            tail_plume(d, (18, 54), (6 + tx, 54 + ty), FUR)

        def far_leg(d):
            d.rectangle([34, 40, 38, 55], fill=SHADE)

        def body(d):
            d.polygon([(18, 40), (28, 20), (44, 18), (48, 36), (44, 56), (16, 56)], fill=FUR)
            d.ellipse([20, 40, 44, 56], fill=FUR)
            d.point([(36, 46), (40, 50), (34, 52)], fill=SHADE)

        def near_leg(d):
            d.rectangle([40, 36, 45, 55], fill=FUR)
            d.line([(40, 55), (46, 55)], fill=FUR, width=3)

        img = new()
        for fn in (tail, far_leg, body, near_leg):
            overlay(img, part(fn))
        overlay(img, head(-8, -6 if i % 2 else -4, mouth_open=True))
        out.append(img)
    return out


def sleep_frames():
    out = []
    for i in range(8):
        b = 2 if i % 4 >= 2 else 0

        def body(d):
            d.ellipse([10, 36 - b, 52, 56], fill=FUR)
            d.line([(16, 54), (46, 54)], fill=SHADE)
            d.point([(24, 42 - b), (34, 41 - b), (44, 43 - b)], fill=SHADE)

        def thigh(d):
            d.ellipse([18, 40 - b, 36, 56], fill=FUR)

        def paws(d):
            d.rectangle([44, 52, 58, 56], fill=FUR)

        def tail(d):
            d.ellipse([2, 46, 16, 56], fill=FUR)

        img = new()
        for fn in (tail, body, thigh, paws):
            overlay(img, part(fn))
        overlay(img, head(-2, 14 - b, mouth_open=False, eyes_closed=True, scarf=False))
        d = ImageDraw.Draw(img)
        for zx, zy in [(50, 14), (54, 9), (58, 4)][:(i // 2) % 4]:
            d.line([(zx, zy), (zx + 3, zy)], fill=ZZZ)
            d.point([(zx + 2, zy + 1), (zx + 1, zy + 2)], fill=ZZZ)
            d.line([(zx, zy + 3), (zx + 3, zy + 3)], fill=ZZZ)
        out.append(img)
    return out


ANIMS = {
    "run":   (run_frames, 90),
    "walk":  (walk_frames, 150),
    "sit":   (sit_frames, 140),
    "wag":   (wag_frames, 110),
    "sleep": (sleep_frames, 350),
    "bark":  (bark_frames, 130),
}


def rgba(img, scale):
    out = Image.new("RGBA", (W, H))
    src, dst = img.load(), out.load()
    for y in range(H):
        for x in range(W):
            if src[x, y]:
                dst[x, y] = PALETTE[src[x, y]] + (255,)
    return out.resize((W * scale, H * scale), Image.NEAREST)


def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main():
    prev = OUT / "preview"
    prev.mkdir(exist_ok=True)
    h = ["// Generated by tools/make_dog.py - do not edit by hand.",
         "#pragma once", "#include <stdint.h>", "",
         f"constexpr int SPRITE_W = {W};", f"constexpr int SPRITE_H = {H};", "",
         "// Palette (RGB565); index 0 is transparent.",
         "const uint16_t DOG_PALETTE[] = {"
         + ", ".join("0x0000" if c is None else f"0x{rgb565(c):04X}" for c in PALETTE) + "};", ""]
    table = []
    for name, (fn, ms) in ANIMS.items():
        frames = fn()
        n = len(frames)
        big = [rgba(f, PREVIEW_SCALE) for f in frames]
        sheet = Image.new("RGBA", (W * PREVIEW_SCALE * n, H * PREVIEW_SCALE))
        for i, f in enumerate(big):
            sheet.paste(f, (i * W * PREVIEW_SCALE, 0))
        sheet.save(prev / f"{name}_sheet.png")
        big[0].save(prev / f"{name}.gif", save_all=True, append_images=big[1:],
                    duration=ms, loop=0, disposal=2, transparency=0)
        h.append(f"const uint8_t DOG_{name.upper()}[{n}][{W * H}] = {{")
        for f in frames:
            h.append("  {" + ",".join(map(str, f.get_flattened_data())) + "},")
        h.append("};")
        table.append(f'  {{"{name.capitalize()}", &DOG_{name.upper()}[0][0], {n}, {ms}}},')
    h += ["", "struct DogAnim { const char* name; const uint8_t* frames; uint8_t count; uint16_t frameMs; };",
          "const DogAnim DOG_ANIMS[] = {", *table, "};",
          "constexpr int DOG_ANIM_COUNT = sizeof(DOG_ANIMS) / sizeof(DOG_ANIMS[0]);", "",
          "// Index into DOG_ANIMS, so sketches can pick an animation by name.",
          "enum DogAnimId : uint8_t { " + ", ".join(f"ANIM_{n.upper()}" for n in ANIMS) + " };", ""]
    (OUT / "dog_sprites.h").write_text("\n".join(h))
    print("ok")


if __name__ == "__main__":
    main()
