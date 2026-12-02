"""XMB images of the port: build/ICON0.PNG (144x80, EBOOT icon), build/PIC1.PNG (480x272, EBOOT background) and the
save data icon runtime/src/save_icon.h (144x80 PNG as a C array).

Own artwork (no game assets): night-blue background, speed streaks, a red/blue police light bar and the port's name
in a bold system font. With the user's own pictures in Pics/ or Images/ (not in git: pic0.png or icon.png for the
icon, background.* for PIC1) those are used for ICON0/PIC1 instead; a portrait background (cover art) is placed
sharp on the right over a blurred, enlarged copy of itself. The save icon always uses the own artwork (it is
compiled into the EBOOT and committed).
Run: python scripts/make_eboot_images.py   (scripts/build.sh picks build/ICON0.PNG and build/PIC1.PNG up)
     python scripts/make_eboot_images.py --release   (own artwork only -> converter/ICON0.PNG, converter/PIC1.PNG)
"""
from __future__ import annotations

import io
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

PROJ = Path(__file__).resolve().parent.parent
OUT = PROJ / "build"
FONTS = ["C:/Windows/Fonts/ariblk.ttf", "C:/Windows/Fonts/impact.ttf",
         "/System/Library/Fonts/Supplemental/Arial Black.ttf", "/usr/share/fonts/truetype/msttcorefonts/Arial_Black.ttf",
         "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"]


def font(size: int) -> ImageFont.FreeTypeFont:
    for f in FONTS:
        if Path(f).exists():
            return ImageFont.truetype(f, size)
    return ImageFont.load_default()


def backdrop(w: int, h: int, seed: int = 3) -> Image.Image:
    """Vertical night gradient, a horizon glow and motion-blurred speed streaks."""
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        t = y / (h - 1)
        d.line([(0, y), (w, y)], fill=(int(8 + 20 * t), int(10 + 16 * t), int(30 + 40 * t)))
    rnd = random.Random(seed)
    streaks = Image.new("RGB", (w, h))
    s = ImageDraw.Draw(streaks)
    for _ in range(w // 3):
        y = rnd.randint(int(h * 0.35), h - 1)
        x = rnd.randint(-w // 2, w)
        ln = rnd.randint(w // 8, w // 2)
        c = rnd.choice([(255, 190, 60), (255, 230, 170), (230, 40, 40), (60, 110, 255)])
        k = 0.25 + 0.75 * (y - h * 0.35) / (h * 0.65)
        s.line([(x, y), (x + ln, y)], fill=tuple(int(v * k) for v in c), width=max(1, h // 136))
    streaks = streaks.filter(ImageFilter.GaussianBlur(radius=max(1, h / 180)))
    return Image.blend(im, Image.composite(streaks, im, streaks.convert("L")), 0.85)


def light_bar(im: Image.Image, box: tuple[int, int, int, int]) -> None:
    """A police light bar: red left, blue right, with a soft glow."""
    x0, y0, x1, y1 = box
    glow = Image.new("RGB", im.size)
    g = ImageDraw.Draw(glow)
    mid = (x0 + x1) // 2
    g.rectangle([x0, y0, mid, y1], fill=(255, 30, 30))
    g.rectangle([mid, y0, x1, y1], fill=(40, 90, 255))
    glow = glow.filter(ImageFilter.GaussianBlur(radius=(y1 - y0) * 1.2))
    im.paste(Image.blend(im, glow, 0.0), (0, 0))
    base = im.copy()
    im.paste(Image.composite(glow, base, glow.convert("L").point(lambda v: min(255, v * 2))), (0, 0))
    d = ImageDraw.Draw(im)
    d.rectangle([x0, y0, mid - 1, y1], fill=(255, 60, 50))
    d.rectangle([mid + 1, y0, x1, y1], fill=(70, 120, 255))


def text_c(im: Image.Image, y: int, s: str, size: int, col, shadow=True) -> None:
    d = ImageDraw.Draw(im)
    f = font(size)
    w = d.textlength(s, font=f)
    x = (im.width - w) / 2
    if shadow:
        d.text((x + max(1, size // 14), y + max(1, size // 14)), s, font=f, fill=(0, 0, 0))
    d.text((x, y), s, font=f, fill=col)


def make_icon() -> Image.Image:
    im = backdrop(144, 80, 7)
    light_bar(im, (40, 6, 104, 10))
    text_c(im, 14, "NFS III", 30, (245, 245, 245))
    text_c(im, 52, "HOT PURSUIT", 13, (255, 180, 40))
    return im


def make_pic() -> Image.Image:
    im = backdrop(480, 272, 11)
    light_bar(im, (150, 70, 330, 78))
    text_c(im, 92, "NEED FOR SPEED III", 34, (245, 245, 245))
    text_c(im, 138, "HOT PURSUIT", 22, (255, 180, 40))
    text_c(im, 236, "PS1 static recompilation for PSP", 12, (150, 160, 190), shadow=False)
    return im


def fit_icon(src: Path, size=(144, 80)) -> Image.Image:
    im = Image.open(src).convert("RGBA")
    im.thumbnail(size, Image.LANCZOS)
    out = Image.new("RGBA", size, (0, 0, 0, 0))
    out.paste(im, ((size[0] - im.width) // 2, (size[1] - im.height) // 2), im)
    return out


def cover(src: Path, size=(480, 272)) -> Image.Image:
    im = Image.open(src).convert("RGB")
    if im.width / im.height < 1.2:                     # portrait / square: sharp copy over a blurred fill
        k = max(size[0] / im.width, size[1] / im.height)
        bg = im.resize((round(im.width * k), round(im.height * k)), Image.LANCZOS)
        x, y = (bg.width - size[0]) // 2, (bg.height - size[1]) // 2
        bg = bg.crop((x, y, x + size[0], y + size[1])).filter(ImageFilter.GaussianBlur(12))
        bg = Image.eval(bg, lambda v: v * 55 // 100)     # darker, so the sharp picture stands out
        h = size[1]
        fg = im.resize((round(im.width * h / im.height), h), Image.LANCZOS)
        bg.paste(fg, (size[0] - fg.width - 24, 0))
        return bg
    k = max(size[0] / im.width, size[1] / im.height)
    im = im.resize((round(im.width * k), round(im.height * k)), Image.LANCZOS)
    x, y = (im.width - size[0]) // 2, (im.height - size[1]) // 2
    return im.crop((x, y, x + size[0], y + size[1]))


def save_icon_header(icon: Image.Image) -> None:
    buf = io.BytesIO()
    icon.convert("RGB").save(buf, "PNG", optimize=True)
    png = buf.getvalue()
    lines = ["/* Generated by scripts/make_eboot_images.py - XMB save data icon (ICON0.PNG, 144x80). */",
             "#pragma once", f"static const unsigned char g_save_icon[{len(png)}] __attribute__((aligned(16))) = {{"]
    for i in range(0, len(png), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in png[i:i + 16]) + ",")
    lines.append("};")
    (PROJ / "runtime" / "src" / "save_icon.h").write_text(chr(10).join(lines) + chr(10), newline=chr(10))


def main() -> None:
    import sys
    if "--release" in sys.argv:    # the converter's neutral images (own artwork only, committed): converter/*.PNG
        make_icon().save(PROJ / "converter" / "ICON0.PNG")
        make_pic().save(PROJ / "converter" / "PIC1.PNG")
        print("converter/ICON0.PNG, converter/PIC1.PNG")
        return
    OUT.mkdir(exist_ok=True)
    own = make_icon()
    dirs = [d for d in (PROJ / "Pics", PROJ / "Images") if d.is_dir()]
    user_icon = next((d / n for d in dirs for n in ("pic0.png", "icon.png") if (d / n).exists()), None)
    bg = next((p for d in dirs for p in sorted(d.glob("background.*"))), None)
    (fit_icon(user_icon) if user_icon else own).save(OUT / "ICON0.PNG")
    (cover(bg) if bg else make_pic()).save(OUT / "PIC1.PNG")
    print("icon:", user_icon or "own artwork", "| background:", bg or "own artwork")
    save_icon_header(own)          # always the own artwork: it is compiled into the EBOOT
    print("build/ICON0.PNG, build/PIC1.PNG, runtime/src/save_icon.h")


if __name__ == "__main__":
    main()
