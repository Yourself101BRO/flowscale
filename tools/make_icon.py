#!/usr/bin/env python3
"""Renders the Lossful Shrinking icon (original artwork) to a multi-size .ico.

Pure Python (no PIL): signed-distance shapes, 4x4 supersampling, PNG-in-ICO.
The same mark is drawn in-app by MainWindow::Logo().
    python3 tools/make_icon.py src/app/LossfulShrinking.ico [preview.png]
"""
import math, struct, sys, zlib

TEAL_TOP, TEAL_BOT = (0x4F, 0xD8, 0xC6), (0x1E, 0x9E, 0x8E)
INK = (0x07, 0x21, 0x1D)

def sd_round_box(px, py, cx, cy, hw, hh, r):
    qx, qy = abs(px - cx) - hw + r, abs(py - cy) - hh + r
    return math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - r

def sd_segment(px, py, ax, ay, bx, by, w):
    pax, pay, bax, bay = px - ax, py - ay, bx - ax, by - ay
    h = max(0.0, min(1.0, (pax * bax + pay * bay) / (bax * bax + bay * bay)))
    return math.hypot(pax - bax * h, pay - bay * h) - w / 2

def sample(x, y):
    """Colour (r,g,b,a) at unit coords x,y in [0,1]."""
    tile = sd_round_box(x, y, 0.5, 0.5, 0.47, 0.47, 0.13)
    if tile > 0: return (0, 0, 0, 0)
    t = y
    col = tuple(TEAL_TOP[i] * (1 - t) + TEAL_BOT[i] * t for i in range(3))
    ink = sd_round_box(x, y, 0.5, 0.5, 0.11, 0.11, 0.025)
    w, a0, a1, hd = 0.075, 0.19, 0.36, 0.085
    for sx, sy, ox, oy in ((1, 1, 0, 0), (-1, 1, 1, 0), (1, -1, 0, 1), (-1, -1, 1, 1)):
        p0 = (ox + sx * a0, oy + sy * a0); p1 = (ox + sx * a1, oy + sy * a1)
        ink = min(ink, sd_segment(x, y, *p0, *p1, w),
                  sd_segment(x, y, *p1, p1[0] - sx * hd, p1[1], w),
                  sd_segment(x, y, *p1, p1[0], p1[1] - sy * hd, w))
    if ink < 0: col = INK
    return (*col, 255)

def render(n, ss=4):
    px = bytearray()
    for j in range(n):
        px.append(0)
        for i in range(n):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sj in range(ss):
                for si in range(ss):
                    r, g, b, a = sample((i + (si + 0.5) / ss) / n, (j + (sj + 0.5) / ss) / n)
                    acc[0] += r * a; acc[1] += g * a; acc[2] += b * a; acc[3] += a
            a = acc[3] / (ss * ss)
            if acc[3] > 0:
                px += bytes((int(acc[0] / acc[3] + .5), int(acc[1] / acc[3] + .5), int(acc[2] / acc[3] + .5), int(a + .5)))
            else:
                px += bytes(4)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(px), 9)) + chunk(b"IEND", b""))

def main():
    out = sys.argv[1]
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    pngs = [render(s) for s in sizes]
    hdr = struct.pack("<HHH", 0, 1, len(sizes))
    off = 6 + 16 * len(sizes)
    dirs, data = b"", b""
    for s, p in zip(sizes, pngs):
        dirs += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(p), off + len(data))
        data += p
    open(out, "wb").write(hdr + dirs + data)
    if len(sys.argv) > 2: open(sys.argv[2], "wb").write(pngs[-1])

if __name__ == "__main__":
    main()
