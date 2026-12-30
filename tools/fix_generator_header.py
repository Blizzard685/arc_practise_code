# -*- coding: utf-8 -*-
"""重写 PracticeGenerator 的类注释（那段在 GBK 往返里被吃掉了换行，已无法自动还原）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

START = 19   # 0-based：第 20 行
END = 25     # 0-based：第 25 行（不含）

NEW = """/**
 * 练习谱面生成器（**在平板本地跑**，不依赖电脑）。
 *
 * 口径与 PC 侧工具完全一致（同一套算法在 Python 侧已全量验证过）：
 *   · 切片：按时间（取与区间有交集的物件 + 边界裁剪）/ 按物量（第 i0..i1 个物件）
 *   - 时间轴整体平移到 0，timing 点跟着平移（t0 处生效的那条挪到 0）
 *   - 变速：t' = t/s、bpm' = bpm×s、beats 不变、arctap 逐个缩放；时长做物量匹配微调
 *   - 物量：tap/arctap +1；hold/arc 按起点 BPM 的判定块（L ≤ I 记 1）
 *
 * 产物：ArcHelper/charts/<包名>.zip（裸 ZIP 契约：根目录 songlist.json + <slot>.aff
 * + base.ogg/base.wav + base.jpg），下一次启动时导入进游戏曲库。
 *
 * 难度处理（需求方 2026-10-01 定的口径）：生成物**一律写 PST 槽位**、**定数照搬原难度**，
 * 这样无论原谱是 FTR 还是 BYD 都能显示（曲包界面不一定有 BYD 页签），
 * 靠标题里的难度字母区分来源。 */""".split("\n")


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")
    print("原 %d..%d 行：" % (START + 1, END))
    for i in range(START, END):
        print("   %s" % lines[i][:70])
    out = lines[:START] + NEW + lines[END:]
    PATH.write_text("\n".join(out), encoding="utf-8", newline="\n")
    print("已重写 %d 行注释" % len(NEW))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
