"""Draw-order view of a geframe.bin: state commands (E1/E2/E6) and the primitives touching a screen box, in list
order.  python -I scripts/dev/geseq.py <geframe.bin> [x0 y0 x1 y1 (drawing-area-relative)]"""
import importlib.util
import struct
import sys

spec = importlib.util.spec_from_file_location("gf", __file__.replace("geseq.py", "geframe.py"))
gf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gf)
data = open(sys.argv[1], "rb").read()
box = [int(v) for v in sys.argv[2:6]] if len(sys.argv) >= 6 else [0, 150, 319, 239]
h = gf.HDR.unpack_from(data, 0)
madr = h[1]
ram = data[gf.HDR.size:gf.HDR.size + gf.RAM]
w32 = lambda a: struct.unpack_from("<I", ram, a & 0x1FFFFC)[0]
adr, seq, guard = madr, 0, 0
while guard < 0x40000:
    guard += 1
    hdr = w32(adr)
    n = hdr >> 24
    p = adr + 4
    i = 0
    while i < n:
        c = w32(p + 4 * i)
        op = c >> 24
        ln = gf.cmd_len(op)
        if ln < 0:
            ln = 1
            while i + ln < n and (w32(p + 4 * (i + ln)) & 0xF000F000) != 0x50005000:
                ln += 1
            ln += 1
        seq += 1
        if op in (0xE1, 0xE2, 0xE6):
            print(f"{seq:6d} {op:02x} {c:08x}")
        elif 0x20 <= op < 0x40:
            verts = 4 if op & 8 else 3
            per = 1 + (1 if op & 4 else 0) + (1 if op & 0x10 else 0)
            k, xs, ys = 1, [], []
            for v in range(verts):
                if v > 0 and op & 0x10:
                    k += 1
                xy = w32(p + 4 * (i + k))
                xs.append(gf.sx11(xy)); ys.append(gf.sx11(xy >> 16))
                k += 1 + (1 if op & 4 else 0)
            if max(xs) >= box[0] and min(xs) <= box[2] and max(ys) >= box[1] and min(ys) <= box[3]:
                extra = ""
                if op & 4:
                    clut = w32(p + 4 * (i + 2)) >> 16
                    tp = w32(p + 4 * (i + (5 if op & 0x10 else 4))) >> 16
                    extra = f"tp {tp:03x} d{tp >> 7 & 3} clut {clut:04x}"
                print(f"{seq:6d} prim {op:02x} y {min(ys)}..{max(ys)} {extra}")
        i += ln
    nxt = hdr & 0xFFFFFF
    if nxt == 0xFFFFFF:
        break
    adr = nxt
