"""Builds the app icon (ESP32Companion/Assets/dial.ico): the sitting dog on a round Dial face.

The art is drawn on a 1024 px canvas (pixel art scaled up with nearest-neighbour) and scaled down
smoothly for each icon size. Sizes up to 32 px show a close-up of the dog's face, which stays
readable in the tray; larger sizes show the whole dog sitting on the grass inside the dial ring.

    python DogPixel/tools/make_icon.py
"""

from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
ART = ROOT / "DogPixel" / "art" / "sit.png"
OUT = ROOT / "ESP32Companion" / "Assets" / "dial.ico"
PREVIEW = ROOT / "ESP32Companion" / "Assets" / "dial-preview.png"

N = 1024
C = N // 2
BODY = (43, 47, 58, 255)        # the Dial's dark housing
RIM = (92, 99, 116, 255)        # its lighter edge
SKY = (24, 30, 58, 255)         # the screen background (matches the firmware)
GROUND = (38, 62, 46, 255)
GRASS_TOP = (84, 132, 86, 255)
TRACK = (18, 18, 22, 255)
RING = (0, 210, 255, 255)       # the firmware's cyan gauge


def disc(draw, r, fill):
    draw.ellipse((C - r, C - r, C + r, C + r), fill=fill)


def face(dog: Image.Image, dog_box, ring=True) -> Image.Image:
    """The dial: housing, screen with grass, gauge ring, and `dog` pasted into `dog_box`."""
    img = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    disc(d, 508, RIM)
    disc(d, 488, BODY)

    screen = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    s = ImageDraw.Draw(screen)
    disc(s, 440, SKY)
    ground_y = dog_box[3] - 18
    s.rectangle((0, ground_y, N, N), fill=GROUND)
    s.rectangle((0, ground_y, N, ground_y + 16), fill=GRASS_TOP)
    mask = Image.new("L", (N, N), 0)
    disc(ImageDraw.Draw(mask), 440, 255)
    img.paste(screen, (0, 0), mask)

    if ring:  # 270 degree gauge with the gap at the bottom, ~80 % lit, as on the Dial
        r_out, w = 436, 34
        box = (C - r_out, C - r_out, C + r_out, C + r_out)
        d.arc(box, 135, 405, fill=TRACK, width=w)
        d.arc(box, 135, 135 + 270 * 0.8, fill=RING, width=w)

    x0, y0, x1, y1 = dog_box
    img.alpha_composite(dog.resize((x1 - x0, y1 - y0), Image.NEAREST), (x0, y0))
    return img


def main():
    art = Image.open(ART).convert("RGBA")

    full = face(art, (192, 170, 192 + 640, 170 + 640))           # whole dog, 10x
    head = art.crop((22, 0, 60, 38))                              # face + bandana
    close = face(head, (150, 120, 150 + 722, 120 + 722), ring=False)

    sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
    frames = [(close if s <= 32 else full).resize((s, s), Image.LANCZOS) for s in sizes]
    OUT.parent.mkdir(parents=True, exist_ok=True)
    frames[-1].save(OUT, format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])

    # A side-by-side preview of a few sizes, for reviewing the icon.
    shown = [256, 64, 32, 16]
    sheet = Image.new("RGBA", (sum(shown) + 30 * len(shown), 256 + 20), (240, 240, 244, 255))
    x = 10
    for s in shown:
        sheet.alpha_composite(frames[sizes.index(s)], (x, 10 + (256 - s) // 2))
        x += s + 30
    sheet.save(PREVIEW)
    print(f"wrote {OUT.relative_to(ROOT)} ({', '.join(map(str, sizes))} px) and {PREVIEW.name}")


if __name__ == "__main__":
    main()
