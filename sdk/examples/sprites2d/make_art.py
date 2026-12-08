"""Draws the Sprites 2D example's pictures into romfs/ (they are already
there; run this only to change them).

    py sdk/examples/sprites2d/make_art.py

tiles.png goes through sdk/g3dconv.py --2d into romfs/tiles.g3t, the GPU's
own layout, so the console loads it without decoding a PNG; the rest stay
PNG files, which g2d_texture_load() reads as well. Needs Pillow.
"""
import math
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROMFS = HERE / "romfs"
ART = HERE / "art"

OUTLINE = (28, 22, 36, 255)


def px(img, x, y, c):
    if 0 <= x < img.width and 0 <= y < img.height:
        img.putpixel((x, y), c)


def noise(x, y, seed=0):
    """Repeatable pixel noise in 0..1."""
    n = (x * 374761393 + y * 668265263 + seed * 2246822519) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFF) / 65535.0


# ---- Tiles: 16 x 16, eight across ----------------------------------------

def tile_ground(img, ox, grass):
    for y in range(16):
        for x in range(16):
            n = noise(x, y, 1)
            c = (122, 78, 52) if n > 0.18 else (98, 60, 40)
            if noise(x // 3, y // 3, 7) > 0.86:
                c = (150, 140, 128)  # a stone
            px(img, ox + x, y, c + (255,))
    if grass:
        for x in range(16):
            depth = 4 + (1 if noise(x, 0, 3) > 0.5 else 0) + (1 if x % 5 == 2 else 0)
            for y in range(depth):
                c = (98, 196, 82) if y < depth - 1 else (58, 138, 60)
                if y == 0:
                    c = (150, 230, 110)
                px(img, ox + x, y, c + (255,))


def tile_brick(img, ox):
    for y in range(16):
        for x in range(16):
            row = y // 4
            off = 4 if row % 2 else 0
            mortar = y % 4 == 3 or (x + off) % 8 == 7
            shade = 0.9 + 0.2 * noise((x + off) // 8, row, 5)
            c = (64, 58, 72) if mortar else tuple(int(v * shade) for v in (150, 140, 160))
            if not mortar and y % 4 == 0:
                c = tuple(min(255, v + 24) for v in c)
            px(img, ox + x, y, c + (255,))


def tile_platform(img, ox):
    for x in range(16):
        for y in range(7):
            c = (176, 120, 70) if y < 5 else (120, 76, 44)
            if y == 0:
                c = (214, 160, 100)
            if x in (0, 15) or y == 6:
                c = OUTLINE[:3]
            px(img, ox + x, y, c + (255,))
        if x in (3, 12):
            for y in range(7, 11):  # pegs under it
                px(img, ox + x, y, (120, 76, 44, 255))


def tile_crate(img, ox):
    for y in range(16):
        for x in range(16):
            edge = x in (0, 15) or y in (0, 15)
            frame = x in (1, 2, 13, 14) or y in (1, 2, 13, 14) or abs(x - y) <= 1
            c = OUTLINE[:3] if edge else (196, 134, 66) if frame else (150, 96, 48)
            if not edge and not frame and y % 4 == 0:
                c = (130, 84, 42)
            px(img, ox + x, y, c + (255,))


def tile_bush(img, ox):
    d = ImageDraw.Draw(img)
    for cx, cy, r in ((5, 11, 5), (11, 10, 5), (8, 7, 5)):
        d.ellipse((ox + cx - r, cy - r, ox + cx + r, cy + r), fill=(46, 122, 64, 255))
    for cx, cy, r in ((5, 10, 3), (11, 9, 3), (8, 6, 3)):
        d.ellipse((ox + cx - r, cy - r, ox + cx + r - 1, cy + r - 1), fill=(84, 170, 84, 255))
    for x in range(16):
        if img.getpixel((ox + x, 15))[3]:
            px(img, ox + x, 15, (36, 92, 52, 255))


def tile_flower(img, ox, petal):
    for y in range(8, 16):
        px(img, ox + 8, y, (58, 138, 60, 255))
    px(img, ox + 7, 12, (58, 138, 60, 255))
    px(img, ox + 6, 11, (98, 196, 82, 255))
    for dx, dy in ((0, -2), (2, 0), (0, 2), (-2, 0), (1, -1), (1, 1), (-1, 1), (-1, -1)):
        px(img, ox + 8 + dx, 6 + dy, petal)
    px(img, ox + 8, 6, (255, 220, 90, 255))


def tile_tuft(img, ox):
    for x, h in ((3, 4), (5, 6), (7, 3), (9, 5), (11, 7), (13, 4)):
        for y in range(16 - h, 16):
            c = (98, 196, 82, 255) if y > 16 - h else (150, 230, 110, 255)
            px(img, ox + x, y, c)


def make_tiles():
    img = Image.new("RGBA", (128, 16), (0, 0, 0, 0))
    tile_ground(img, 0, True)          # 0 grass on top
    tile_ground(img, 16, False)        # 1 earth
    tile_brick(img, 32)                # 2 stone bricks
    tile_platform(img, 48)             # 3 a platform you can jump up through
    tile_crate(img, 64)                # 4 crate
    tile_bush(img, 80)                 # 5 bush
    tile_flower(img, 96, (240, 90, 120, 255))   # 6 flower
    tile_tuft(img, 112)                # 7 grass
    return img


# ---- The hero: 16 x 24 frames ---------------------------------------------

SKIN = (246, 200, 160, 255)
HAIR = (120, 60, 140, 255)
TUNIC = (100, 232, 200, 255)   # the OS's accent colour
TUNIC_D = (54, 160, 150, 255)
BOOT = (70, 50, 70, 255)


def hero_frame(img, ox, bob=0, legs=(0, 0), arms=(0, 0), jump=False, fall=False):
    d = ImageDraw.Draw(img)
    top = 2 + bob
    # legs: (left, right) forward offsets in pixels
    for i, lx in enumerate((6, 9)):
        f = legs[i]
        y0 = top + 15
        lift = 2 if jump and i == 0 else 0
        for y in range(y0, 22 - lift):
            px(img, ox + lx + (f if y > y0 + 2 else f // 2), y, TUNIC_D if y < y0 + 2 else (60, 70, 110, 255))
            px(img, ox + lx + 1 + (f if y > y0 + 2 else f // 2), y, TUNIC_D if y < y0 + 2 else (60, 70, 110, 255))
        bx = ox + lx + f - (1 if i == 0 else 0)
        d.rectangle((bx, 22 - lift, bx + 2, 23 - lift), fill=BOOT)
    # body
    d.rectangle((ox + 5, top + 9, ox + 10, top + 16), fill=TUNIC)
    d.rectangle((ox + 5, top + 15, ox + 10, top + 16), fill=TUNIC_D)
    d.line((ox + 5, top + 13, ox + 10, top + 13), fill=(240, 200, 90, 255))  # belt
    # arms
    for i, ax in enumerate((4, 11)):
        a = arms[i]
        ay = top + 10 + (-3 if (jump or fall) else 0)
        d.line((ox + ax, ay, ox + ax + a, ay + 4), fill=SKIN)
    # head
    d.rectangle((ox + 5, top + 2, ox + 11, top + 8), fill=SKIN)
    d.rectangle((ox + 4, top, ox + 11, top + 3), fill=HAIR)       # fringe
    d.rectangle((ox + 4, top, ox + 5, top + 7), fill=HAIR)        # back of the hair
    px(img, ox + 3, top + 6, HAIR)
    px(img, ox + 3, top + 7, HAIR)
    px(img, ox + 9, top + 5, OUTLINE)                               # eye (facing right)
    px(img, ox + 10, top + 7, (220, 140, 130, 255))                 # cheek
    # outline everything drawn
    pts = [(x, y) for y in range(24) for x in range(16) if img.getpixel((ox + x, y))[3]]
    filled = set(pts)
    for x, y in pts:
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            q = (x + dx, y + dy)
            if 0 <= q[0] < 16 and 0 <= q[1] < 24 and q not in filled:
                px(img, ox + q[0], q[1], OUTLINE)


def make_hero():
    img = Image.new("RGBA", (128, 24), (0, 0, 0, 0))
    hero_frame(img, 0, 0)                                   # 0 idle
    hero_frame(img, 16, 1)                                  # 1 idle, breathing
    hero_frame(img, 32, 0, (2, -2), (2, -2))                # 2..5 run
    hero_frame(img, 48, 1, (0, 0), (0, 0))
    hero_frame(img, 64, 0, (-2, 2), (-2, 2))
    hero_frame(img, 80, 1, (0, 0), (0, 0))
    hero_frame(img, 96, 0, (2, -1), (1, 1), jump=True)     # 6 jump
    hero_frame(img, 112, 0, (-1, 1), (2, -2), fall=True)   # 7 fall
    return img


# ---- Coin: 12 x 12, six frames turning --------------------------------------

def make_coin():
    img = Image.new("RGBA", (72, 12), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    for i, half in enumerate((5.5, 4.2, 2.4, 0.8, 2.4, 4.2)):
        ox = i * 12
        d.ellipse((ox + 6 - half, 0.5, ox + 6 + half, 11.5), fill=(180, 110, 20, 255))
        if half > 1:
            d.ellipse((ox + 6 - half + 1, 1.5, ox + 6 + half - 1, 10.5), fill=(255, 204, 60, 255))
        if half > 3:
            d.line((ox + 6, 3, ox + 6, 8), fill=(200, 130, 30, 255))
            px(img, ox + 4, 3, (255, 250, 200, 255))
    return img


# ---- A soft white spark, for added light ------------------------------------

def make_spark():
    img = Image.new("RGBA", (16, 16))
    for y in range(16):
        for x in range(16):
            r = math.hypot(x - 7.5, y - 7.5) / 7.5
            a = max(0.0, 1 - r) ** 1.8
            img.putpixel((x, y), (255, 255, 255, int(a * 255)))
    return img


# ---- Background layers: 256 across, repeating --------------------------------

def make_hills(h, color, top, seed, amp):
    img = Image.new("RGBA", (256, h), (0, 0, 0, 0))
    for x in range(256):
        t = x / 256 * 2 * math.pi
        y = top + amp * (0.5 * math.sin(t * 2 + seed) + 0.3 * math.sin(t * 5 + seed * 2)
                         + 0.2 * math.sin(t * 9 + seed * 3))
        for yy in range(max(0, int(y)), h):
            shade = 1 - 0.25 * (yy - y) / h
            c = tuple(int(v * shade) for v in color)
            if yy - int(y) < 2:
                c = tuple(min(255, v + 30) for v in color)
            img.putpixel((x, yy), c + (255,))
    return img


def make_clouds():
    img = Image.new("RGBA", (64, 24), (0, 0, 0, 0))
    for cx, cy, r in ((16, 15, 8), (28, 11, 10), (42, 13, 9), (52, 16, 6)):
        for y in range(24):
            for x in range(64):
                dd = math.hypot(x - cx, (y - cy) * 1.3)
                if dd < r:
                    a = min(255, int(255 * min(1, (r - dd) / 2.5)))
                    old = img.getpixel((x, y))
                    shade = 255 if y < cy else 228
                    img.putpixel((x, y), (shade, shade, 255, max(old[3], a)))
    return img


def main():
    ROMFS.mkdir(exist_ok=True)
    ART.mkdir(exist_ok=True)
    make_tiles().save(ART / "tiles.png")
    make_hero().save(ROMFS / "hero.png")
    make_coin().save(ROMFS / "coin.png")
    make_spark().save(ROMFS / "spark.png")
    make_hills(96, (92, 110, 168), 34, 0.7, 22).save(ROMFS / "hills_far.png")
    make_hills(72, (62, 136, 100), 26, 2.1, 16).save(ROMFS / "hills_near.png")
    make_clouds().save(ROMFS / "clouds.png")
    conv = HERE.parents[1] / "g3dconv.py"
    return subprocess.run([sys.executable, str(conv), "--2d", str(ART / "tiles.png"),
                           "-o", str(ROMFS / "tiles.g3t")]).returncode


if __name__ == "__main__":
    sys.exit(main())
