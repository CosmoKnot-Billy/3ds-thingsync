#!/usr/bin/env python3
"""Draws assets/icon.png (48x48): a sync ring with three linked dots around
a little 3DS. Pure Python (no image libraries), 4x supersampled."""
import math, struct, zlib, sys

S, N = 4, 48
W = N * S
BG = (14, 30, 52)          # navy
RING = (8, 145, 209)       # Syncthing-ish blue
NODE = (255, 255, 255)
BODY = (60, 64, 72)        # 3DS shell
SCREEN = (150, 220, 255)

def inside_round_rect(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1: return False
    cx = min(max(x, x0 + r), x1 - r); cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r

def dist_seg(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    t = max(0, min(1, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))

c = 24.0
ring_r = 17.5
nodes = [(c + ring_r * math.cos(math.radians(a)), c + ring_r * math.sin(math.radians(a)))
         for a in (-90, 30, 150)]

def color(x, y):  # x, y in icon pixels (float)
    if not inside_round_rect(x, y, 0.5, 0.5, 47.5, 47.5, 9): return None
    col = BG
    d = math.hypot(x - c, y - c)
    if abs(d - ring_r) <= 1.6: col = RING
    for (nx, ny) in nodes:  # spokes from each node toward the middle
        if dist_seg(x, y, nx, ny, c + (nx - c) * 0.62, c + (ny - c) * 0.62) <= 1.0: col = RING
    # the 3DS: top half (screen) and bottom half, hinge between
    if inside_round_rect(x, y, 15, 13, 33, 24, 2): col = BODY
    if inside_round_rect(x, y, 17, 15, 31, 22, 1): col = SCREEN
    if inside_round_rect(x, y, 15.5, 25, 32.5, 35, 2): col = BODY
    if inside_round_rect(x, y, 19, 27, 29, 33, 1): col = SCREEN
    for (nx, ny) in nodes:
        if math.hypot(x - nx, y - ny) <= 3.6: col = NODE
        elif math.hypot(x - nx, y - ny) <= 4.6: col = RING
    return col

rows = []
for py in range(N):
    row = bytearray([0])
    for px in range(N):
        acc = [0, 0, 0, 0]
        for sy in range(S):
            for sx in range(S):
                col = color(px + (sx + 0.5) / S, py + (sy + 0.5) / S)
                if col:
                    acc[0] += col[0]; acc[1] += col[1]; acc[2] += col[2]; acc[3] += 255
        n = S * S
        a = acc[3] // n
        if a:
            k = acc[3] // 255
            row += bytes([acc[0] // k, acc[1] // k, acc[2] // k, a])
        else:
            row += bytes([0, 0, 0, 0])
    rows.append(bytes(row))

def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)

png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", N, N, 8, 6, 0, 0, 0)) +
       chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))
open(sys.argv[1] if len(sys.argv) > 1 else "assets/icon.png", "wb").write(png)
