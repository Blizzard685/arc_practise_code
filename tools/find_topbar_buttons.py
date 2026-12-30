"""在当前屏幕截图里自动定位 Arcaea 顶栏的「设定」按钮（菱形）。

为什么写这个脚本：我手工把预览图坐标换算成屏幕坐标连续错了 4 次
（预览与源图的高宽比不一致，且我一度把预览宽度记成 2506 而不是 1568），
浪费了 8 次 `input tap`。**能自动量的就不要手算。**

做法（只依赖"顶栏那排钻石形按钮是深色"这一条视觉事实）：
  1. 取截图的顶栏横带（默认 y=25..95）；
  2. 逐列求该带的最小亮度，得到"这一列最暗有多暗"；
  3. 亮度 < 阈值的列 = 按钮所在列；相邻列聚成一个 run；
  4. 返回每个 run 的中点 x 与带的中点 y。

用法：
    python tools/find_topbar_buttons.py <screenshot.png> [--band 25 95] [--thresh 110]
输出：每个 run 的 (x_center, y_center, x0, x1)，按 x 升序；
      并标注出与「设定」相对位置（设定在 Arcaea 标题右侧第 3 个钻石）。
"""
from __future__ import annotations

import argparse
import sys

from PIL import Image
import numpy as np


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--band", nargs=2, type=int, default=[25, 95],
                    help="顶栏横带的 y0 y1")
    ap.add_argument("--thresh", type=int, default=110, help="亮度阈值（越小越严）")
    ap.add_argument("--min-width", type=int, default=15, help="run 最小宽度")
    args = ap.parse_args()

    gray = np.asarray(Image.open(args.image).convert("L"))
    h, w = gray.shape
    y0, y1 = args.band
    if not (0 <= y0 < y1 <= h):
        print(f"band {y0}..{y1} 超出图像高度 {h}", file=sys.stderr)
        return 2
    col_min = gray[y0:y1, :].min(axis=0)

    runs: list[tuple[int, int]] = []
    start = None
    for x in range(w):
        if col_min[x] < args.thresh and start is None:
            start = x
        elif col_min[x] >= args.thresh and start is not None:
            if x - start >= args.min_width:
                runs.append((start, x))
            start = None
    if start is not None and w - start >= args.min_width:
        runs.append((start, w))

    print(f"图像 {w}x{h}，顶栏带 y={y0}..{y1}，阈值 {args.thresh}")
    print(f"命中 {len(runs)} 个按钮：")
    yc = (y0 + y1) // 2
    for i, (a, b) in enumerate(runs):
        print(f"  #{i}: x {a}..{b}  中心=({(a + b) // 2}, {yc})  宽={b - a}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
