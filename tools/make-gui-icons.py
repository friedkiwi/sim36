#!/usr/bin/env python3
"""Draw the GUI's icons into src/Gui/res (needs Pillow).

The .ico files are committed; run this only to change them.
"""
import math
import os
from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64]
S = 512   # drawn large, then scaled down
OUT = os.path.join(os.path.dirname(__file__), "..", "src", "Gui", "res")
BLUE, GREEN, RED, AMBER, GREY = "#1f5fa8", "#2e8b3d", "#c0392b", "#d98200", "#4a5560"


def canvas():
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def save(name, im, sizes=SIZES):
    frames = [im.resize((n, n), Image.LANCZOS) for n in sizes]
    frames[-1].save(os.path.join(OUT, name + ".ico"), sizes=[(n, n) for n in sizes], append_images=frames[:-1])


def digits(colour):
    """A heavy 36 lying flat, drawn from rings."""
    im = Image.new("RGBA", (1000, 700), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    # 3: two bowls open to the left.
    d.arc((60, 60, 420, 370), -160, 90, fill=colour, width=112)
    d.arc((40, 260, 460, 640), -90, 160, fill=colour, width=124)
    d.rectangle((200, 262, 290, 372), fill=colour)
    # 6: a ring, and a stem curving up from its left side.
    d.ellipse((500, 240, 920, 640), fill=colour)
    d.arc((500, 60, 1060, 780), 180, 262, fill=colour, width=128)
    d.ellipse((630, 360, 790, 520), fill=(0, 0, 0, 0))
    return im.crop(im.getbbox())


def app():
    # After the covers of the System/36 manuals: a diagonal 36 and a red rule.
    def draw(small):
        im = Image.new("RGBA", (S, S), "#dfe2c8")
        d = ImageDraw.Draw(im)
        if not small:
            d.rectangle((0, 0, S, 118), fill="#a9ae8c")
            d.rectangle((0, 112, S, 128), fill="#c8202f")
        number = digits("#4c5836")
        width = 590 if small else 560
        number = number.resize((width, round(number.height * width / number.width * 1.12)), Image.LANCZOS)
        number = number.rotate(36, resample=Image.BICUBIC, expand=True)
        im.paste(number, ((S - number.width) // 2, (S - number.height) // 2), number)
        mask = Image.new("L", (S, S), 0)
        ImageDraw.Draw(mask).rounded_rectangle((0, 0, S - 1, S - 1), 64, fill=255)
        im.putalpha(mask)
        return im
    sizes = SIZES + [128, 256]
    large, small = draw(False), draw(True)
    frames = [(small if n < 32 else large).resize((n, n), Image.LANCZOS) for n in sizes]
    frames[-1].save(os.path.join(OUT, "sim36.ico"), sizes=[(n, n) for n in sizes], append_images=frames[:-1])


def ipl():
    im, d = canvas()
    d.arc((76, 96, 436, 456), -60, 240, fill=BLUE, width=60)
    d.rounded_rectangle((226, 32, 286, 272), 30, fill=BLUE)
    save("ipl", im)


def start():
    im, d = canvas()
    d.polygon([(120, 64), (120, 448), (440, 256)], fill=GREEN)
    save("start", im)


def stop():
    im, d = canvas()
    d.rounded_rectangle((88, 88, 424, 424), 28, fill=RED)
    save("stop", im)


def reset():
    im, d = canvas()
    d.arc((80, 80, 432, 432), -30, 270, fill=GREY, width=60)
    a = math.radians(-30)
    x, y = 256 + 146 * math.cos(a), 256 + 146 * math.sin(a)
    d.polygon([(x - 110, y + 10), (x + 100, y + 20), (x + 20, y - 140)], fill=GREY)
    save("reset", im)


def diskette():
    im, d = canvas()
    d.rounded_rectangle((48, 48, 464, 464), 24, fill="#30343a")
    d.rectangle((128, 48, 384, 180), fill="#e8e2d0")
    d.ellipse((196, 220, 316, 340), fill="#d0d4d8")
    d.ellipse((232, 256, 280, 304), fill="#30343a")
    d.rounded_rectangle((228, 360, 284, 464), 26, fill="#8a9098")
    save("diskette", im)


def tape():
    im, d = canvas()
    d.ellipse((40, 40, 472, 472), fill="#5b4636")
    d.ellipse((150, 150, 362, 362), fill="#d8dce0")
    d.ellipse((216, 216, 296, 296), fill="#30343a")
    save("tape", im)


def panic():
    im, d = canvas()
    d.polygon([(256, 40), (488, 456), (24, 456)], fill=AMBER)
    d.rounded_rectangle((230, 180, 282, 340), 24, fill="white")
    d.ellipse((228, 366, 284, 422), fill="white")
    save("panic", im)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    for f in (app, ipl, start, stop, reset, diskette, tape, panic):
        f()
