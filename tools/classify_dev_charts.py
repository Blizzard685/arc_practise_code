# -*- coding: utf-8 -*-
r"""把 `ArcHelper/charts/` 的目录清单分成"源曲包 / 练习谱 / 其它"，产出清理清单。

判据（**可复跑、可反驳**）：
  · 练习谱：文件名符合生成器命名 `<song>_<难度字母>_<t|n>_<起>-<止>_<倍率×100>.zip`
    （`PracticeGenerator.generateLocked` 里的 `pkg` 格式串）；
    另有历史面板产物与对照包（`_t_11/12/13`、`.corrupt`、`.part`）。
  · 源曲包：其余 `<小写歌曲名>.zip`（模块的 `source` 包，界面上隐藏）。
  · 其它：既不像练习谱也不像源曲包的名字（人工过目）。

用法：
    python tools\classify_dev_charts.py --listing evidence\round8\device-charts-before.txt \
        --out evidence\round8
"""
from __future__ import annotations

import argparse
import os
import re
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

# 生成器命名：song_DIFF_mode_start-end_rate.zip（难度字母可能是 PST/PRS/FTR/BYD/ETR/INS/槽N）
PRACTICE = re.compile(r"_(PST|PRS|FTR|BYD|ETR|INS)_([tn])_\d+-\d+_\d+\.zip$", re.I)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--listing", required=True)
    ap.add_argument("--out", default="evidence/round8")
    args = ap.parse_args()

    names = []
    with open(args.listing, encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.split()
            if not parts:
                continue
            name = parts[-1]
            if name.endswith((".zip", ".corrupt", ".part", ".zip.corrupt")):
                names.append(name)

    practice, source, other = [], [], []
    for n in names:
        base = n
        if PRACTICE.search(base) or base.endswith((".corrupt", ".part")):
            practice.append(n)
        elif re.fullmatch(r"[a-z0-9]+\.zip", base):
            source.append(n)
        else:
            other.append(n)

    os.makedirs(args.out, exist_ok=True)
    def dump(path, rows):
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n".join(sorted(rows)) + "\n")
    dump(os.path.join(args.out, "device-practice-charts.txt"), practice)
    dump(os.path.join(args.out, "device-source-packs.txt"), source)
    dump(os.path.join(args.out, "device-other.txt"), other)

    print("清单总数        : %d" % len(names))
    print("练习谱（生成物）: %d  → device-practice-charts.txt" % len(practice))
    print("源曲包          : %d  → device-source-packs.txt" % len(source))
    print("其它/待人工过目 : %d  → device-other.txt" % len(other))
    if other:
        print()
        print("其它类：")
        for n in sorted(other):
            print("   ", n)
    print()
    print("练习谱明细：")
    for n in sorted(practice):
        print("   ", n)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
