#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_pack_tile.py —— 生成练习谱曲包的瓦片图（B2）。

规格来自实测：官方 `songs/pack/1080_select_<id>.png` 的主流尺寸是 **374×750**
（41 个包用这个尺寸，见 `计划B-需要反汇编.md` B2）。所以我们也出 374×750。

设计目标（在只能靠像素画的前提下）：
  · 深色底 + 对角线亮带 ⇒ 和官方瓦片放在一起不突兀；
  · 中央一个大字符区（菱形/星形几何），远看像"封面"而不是"坏图"；
  · 不用文字：**包名由引擎用 `name_localized` 画**，图里再写一遍反而会重叠。

输出：PNG（8bit RGBA）。同一套算法在模块侧用 zlib 复刻（utils/…/PackTileImage）。
"""
import struct
import sys
import zlib
from pathlib import Path

W, H = 374, 750

# 调色（深紫 → 近黑，配 Arcaea 曲包观感）
TOP = (26, 20, 48)
BOTTOM = (9, 8, 20)
BAND = (126, 92, 214)      # 对角亮带
ACCENT = (232, 226, 255)   # 强调色（星点/描边）
GLOW = (168, 132, 255)


def lerp(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


def build_pixels():
    px = bytearray(W * H * 4)
    cx, cy = (W - 1) / 2.0, (H - 1) / 2.0
    for y in range(H):
        t = y / (H - 1)
        base = lerp(TOP, BOTTOM, t ** 0.85)
        for x in range(W):
            r, g, b = base
            # 对角亮带：沿 (x + y) 的窄带
            d = (x + y) - (0.62 * (W + H))
            ad = abs(d)
            if ad < 26:
                k = (1.0 - ad / 26.0) ** 2 * 0.55
                r, g, b = lerp((r, g, b), BAND, k)
            # 中心光晕
            dx, dy = x - cx, y - cy
            dist = (dx * dx + dy * dy) ** 0.5
            if dist < 210:
                k = (1.0 - dist / 210.0) ** 2 * 0.28
                r, g, b = lerp((r, g, b), GLOW, k)
            # 边框内描边
            edge = min(x, y, W - 1 - x, H - 1 - y)
            if edge < 3:
                r, g, b = lerp((r, g, b), ACCENT, 0.20)
            # 中央菱形轮廓
            dm = abs(dx) / 96.0 + abs(dy) / 168.0
            if 0.86 < dm < 1.0:
                r, g, b = lerp((r, g, b), ACCENT, 0.85)
            i = (y * W + x) * 4
            px[i] = r
            px[i + 1] = g
            px[i + 2] = b
            px[i + 3] = 255
    return px


def stars(px):
    """几颗星点，避免整张图过于空。"""
    pts = [(78, 168, 3), (300, 214, 2), (96, 566, 2), (286, 604, 3), (188, 92, 2)]
    for sx, sy, rad in pts:
        for y in range(max(0, sy - rad), min(H, sy + rad + 1)):
            for x in range(max(0, sx - rad), min(W, sx + rad + 1)):
                if (x - sx) ** 2 + (y - sy) ** 2 <= rad * rad:
                    i = (y * W + x) * 4
                    px[i] = min(255, px[i] + 150)
                    px[i + 1] = min(255, px[i + 1] + 150)
                    px[i + 2] = min(255, px[i + 2] + 120)


def write_png(path, px):
    raw = bytearray()
    stride = W * 4
    for y in range(H):
        raw.append(0)                       # filter type 0
        raw += px[y * stride:(y + 1) * stride]

    def chunk(tag, data):
        out = struct.pack(">I", len(data)) + tag + data
        return out + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    Path(path).write_bytes(png)
    return len(png)


def main(argv):
    out = argv[0] if argv else "pack-tile-generated.png"
    px = build_pixels()
    stars(px)
    size = write_png(out, px)
    print("已生成 %s（%dx%d，%d 字节）" % (out, W, H, size))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
