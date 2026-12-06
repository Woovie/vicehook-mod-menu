#!/usr/bin/env python3
"""topng.py RAW PNG [--crop]: a harness frame over a grey stand-in for the game, as a PNG.
--crop: only the box around what was drawn (plus a margin)."""
import struct, sys, zlib

raw, png = sys.argv[1], sys.argv[2]
crop = '--crop' in sys.argv
with open(raw, 'rb') as f:
    w, h, l, t, r, b = map(int, f.readline().split())
    px = f.read()
x0, y0, x1, y1 = 0, 0, w, h
if crop and r > l and b > t:
    m = 16
    x0, y0, x1, y1 = max(0, l - m), max(0, t - m), min(w, r + m), min(h, b + m)
rows = []
for y in range(y0, y1):
    line = bytearray(b'\0')
    for x in range(x0, x1):
        i = (y * w + x) * 4
        pb, pg, pr, pa = px[i], px[i + 1], px[i + 2], px[i + 3]
        # A game-like backdrop: a soft gradient with a checker, so transparency shows.
        bg = 70 + (40 * y) // h + (12 if ((x // 32) + (y // 32)) % 2 else 0)
        k = 255 - pa
        line += bytes((pr + bg * k // 255, pg + bg * k // 255, pb + (bg + 10) * k // 255))
    rows.append(bytes(line))
def chunk(t, d):
    c = t + d
    return struct.pack('>I', len(d)) + c + struct.pack('>I', zlib.crc32(c) & 0xffffffff)
with open(png, 'wb') as f:
    f.write(b'\x89PNG\r\n\x1a\n')
    f.write(chunk(b'IHDR', struct.pack('>IIBBBBB', x1 - x0, y1 - y0, 8, 2, 0, 0, 0)))
    f.write(chunk(b'IDAT', zlib.compress(b''.join(rows), 6)))
    f.write(chunk(b'IEND', b''))
