#!/usr/bin/env python3
"""Draws the HOME Menu banner for the .cia: assets/banner.png (256x128, the
app logo plus its name in pixel letters) and assets/banner.wav (a short
two-note chime). Pure Python, no libraries. Run from the project root."""
import math, struct, zlib, wave

W, H, S = 256, 128, 4
BG = (14, 30, 52); BG2 = (22, 46, 78)
RING = (8, 145, 209); NODE = (255, 255, 255)
BODY = (60, 64, 72); SCREEN = (150, 220, 255); TEXT = (255, 255, 255)

def rrect(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1: return False
    cx = min(max(x, x0 + r), x1 - r); cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r

def seg(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    t = max(0, min(1, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))

# the logo, in 48-unit icon coordinates, drawn at (LX, LY) scaled by K
LX, LY, K = 10, 14, 2.1
c, rr = 24.0, 17.5
nodes = [(c + rr * math.cos(math.radians(a)), c + rr * math.sin(math.radians(a))) for a in (-90, 30, 150)]

def logo(x, y):
    x, y = (x - LX) / K, (y - LY) / K
    col = None
    d = math.hypot(x - c, y - c)
    if abs(d - rr) <= 1.6: col = RING
    for nx, ny in nodes:
        if seg(x, y, nx, ny, c + (nx - c) * .62, c + (ny - c) * .62) <= 1.0: col = RING
    if rrect(x, y, 15, 13, 33, 24, 2): col = BODY
    if rrect(x, y, 17, 15, 31, 22, 1): col = SCREEN
    if rrect(x, y, 15.5, 25, 32.5, 35, 2): col = BODY
    if rrect(x, y, 19, 27, 29, 33, 1): col = SCREEN
    for nx, ny in nodes:
        if math.hypot(x - nx, y - ny) <= 3.6: col = NODE
        elif math.hypot(x - nx, y - ny) <= 4.6: col = RING
    return col

FONT = {  # 5x7
    '3': ["11110", "00001", "00001", "01110", "00001", "00001", "11110"],
    'D': ["11110", "10001", "10001", "10001", "10001", "10001", "11110"],
    'S': ["01111", "10000", "10000", "01110", "00001", "00001", "11110"],
    'T': ["11111", "00100", "00100", "00100", "00100", "00100", "00100"],
    'H': ["10001", "10001", "10001", "11111", "10001", "10001", "10001"],
    'I': ["11111", "00100", "00100", "00100", "00100", "00100", "11111"],
    'N': ["10001", "11001", "10101", "10011", "10001", "10001", "10001"],
    'G': ["01111", "10000", "10000", "10111", "10001", "10001", "01111"],
    'Y': ["10001", "10001", "01010", "00100", "00100", "00100", "00100"],
    'C': ["01111", "10000", "10000", "10000", "10000", "10000", "01111"],
}
def text_pixels(s, x0, y0, sc):
    px = set()
    for i, ch in enumerate(s):
        for r, line in enumerate(FONT[ch]):
            for k, b in enumerate(line):
                if b == '1':
                    for dy in range(sc):
                        for dx in range(sc):
                            px.add((x0 + (i * 6 + k) * sc + dx, y0 + r * sc + dy))
    return px
TXT1 = text_pixels("3DS", 128, 30, 5)          # blue, big
TXT2 = text_pixels("THINGSYNC", 128, 74, 2)    # white

def color(x, y):
    if not rrect(x, y, 1, 1, W - 1, H - 1, 14): return None
    t = y / H
    col = tuple(int(BG[i] * (1 - t) + BG2[i] * t) for i in range(3))
    l = logo(x, y)
    return l or col

rows = []
for py in range(H):
    row = bytearray([0])
    for px in range(W):
        if (px, py) in TXT1: row += bytes(RING + (255,)); continue
        if (px, py) in TXT2: row += bytes(TEXT + (255,)); continue
        acc = [0, 0, 0, 0]
        for sy in range(S):
            for sx in range(S):
                col = color(px + (sx + .5) / S, py + (sy + .5) / S)
                if col: acc[0] += col[0]; acc[1] += col[1]; acc[2] += col[2]; acc[3] += 255
        a = acc[3] // (S * S)
        if a:
            k = acc[3] // 255
            row += bytes([acc[0] // k, acc[1] // k, acc[2] // k, a])
        else:
            row += bytes(4)
    rows.append(bytes(row))

def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
open("assets/banner.png", "wb").write(
    b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)) +
    chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))

# chime: two soft bell notes (E6 then B6), 1.2 s, mono 16-bit
RATE = 32000
samples = []
for i in range(int(RATE * 1.2)):
    t = i / RATE
    v = 0.0
    for start, f in ((0.0, 1318.5), (0.18, 1975.5)):
        if t >= start:
            u = t - start
            v += math.sin(2 * math.pi * f * u) * math.exp(-u * 5) * 0.28
            v += math.sin(2 * math.pi * f * 2 * u) * math.exp(-u * 9) * 0.06
    v *= min(1.0, i / 64)  # no click at the start
    samples.append(int(max(-1, min(1, v)) * 32000))
w = wave.open("assets/banner.wav", "wb")
w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE)
w.writeframes(struct.pack("<%dh" % len(samples), *samples)); w.close()
print("wrote assets/banner.png and assets/banner.wav")
