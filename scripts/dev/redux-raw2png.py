"""Convert PCSX-Redux Lua screenshots (header "<w> <h> <bpp>\n" + pixels, see build/ref/*.lua) to PNG.
   python -I scripts/dev/redux-raw2png.py <in.raw>... -> <in>.png"""
import sys
from PIL import Image

for p in sys.argv[1:]:
    raw = open(p, "rb").read()
    nl = raw.index(b"\n")
    w, h = raw[:nl].decode().split()[:2]   # third field: bpp (a cdata enum string)
    w, h, d = int(w), int(h), raw[nl + 1:]
    if len(d) >= w * h * 3:                  # 24-bit, else 15-bit
        im = Image.frombytes("RGB", (w, h), d[:w * h * 3])
    else:
        px = bytearray()
        for i in range(0, w * h * 2, 2):
            v = d[i] | d[i + 1] << 8
            px += bytes(((v & 31) << 3, (v >> 5 & 31) << 3, (v >> 10 & 31) << 3))
        im = Image.frombytes("RGB", (w, h), bytes(px))
    im.save(p[:-4] + ".png")
