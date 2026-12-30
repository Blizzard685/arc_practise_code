# -*- coding: utf-8 -*-
r"""定点检查：引擎的**难度选择器**怎么把槽位变成贴图名（回答"显示名从哪来"）。

背景（需求方 2026-10-14 口径）：他们的架构"只有 PST/PRS/FTR 三个难度标签、
难度最高 10"，而官方还有 BYD / INSCRIBED / ETERNAL 且定数到 12。
本脚本不猜，只在**已验证的选址**上取指令/字符串证据：

  靶子：D:\arc-work\re\libcocos2dcpp.so（Build ID 5f0b4a0b58eeb5ed2f4ed572c3d7cf7d02f227f4）
  注意：tools/re-notes/text.disasm.txt 是 **UTF-16LE**，必须用 encoding='utf-16' 读。

已知地址（来自 evidence/research-label/报告.md，均有 FDE/指令双证）：
  · 0x997578  难度条/格子刷新（class-3/INSCRIBED 专用，5408 B）
  · 0x1859164 单格刷新（2812 B）
  · 0x1645ABC..0x1645CB8 难度条刷新函数（用 `**(bar+0x330)+0x28`）
  · 0x997FFC-0x9980EC 变体串拼接区（`to_string(N)` + `insert(0,"3-")`）

用法：
    python tools\probe_difficulty_selector.py            # 全跑
    python tools\probe_difficulty_selector.py --strings  # 只找字符串/贴图名
"""
from __future__ import annotations

import argparse
import io
import os
import re
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

DISASM = r"tools\re-notes\text.disasm.txt"
RANGES = {
    "难度条刷新（class-3/INSCRIBED 专用）": (0x997578, 0x998AE8),
    "单格刷新": (0x1859164, 0x1859C60),
    "难度条刷新（+0x28 驱动）": (0x1645ABC, 0x1645CB8),
    "变体串拼接区": (0x997FFC, 0x9980EC),
}
# 我们关心的字符串（ASCII，避免中文 .so 里的编码问题）
NEEDLES = [
    "difficulty_selector", "3-1", "hidden", "1080_", "DifficultySelector",
    "ratingClassAlias", "launch", "beyond", "inscribed", "eternal",
]


def scan_disasm() -> None:
    if not os.path.exists(DISASM):
        print("!! 找不到 %s" % DISASM)
        return
    print("=== 在反汇编缓存里按地址范围摘指令（UTF-16LE）===")
    hits = {k: [] for k in RANGES}
    with io.open(DISASM, encoding="utf-16", errors="replace") as f:
        for line in f:
            m = re.match(r"\s*([0-9a-f]{6,9}):\s", line)
            if not m:
                continue
            try:
                addr = int(m.group(1), 16)
            except ValueError:
                continue
            for name, (lo, hi) in RANGES.items():
                if lo <= addr < hi and len(hits[name]) < 400:
                    hits[name].append(line.rstrip()[:150])
    for name, rows in RANGES.items():
        print()
        print("--- %s  0x%x..0x%x  摘到 %d 条 ---" % (name, rows[0], rows[1], len(hits[name])))
        for r in hits[name][:60]:
            print("   ", r)


def scan_strings() -> None:
    print()
    print("=== .so 里的字符串（UTF-8 裸扫）===")
    p = r"D:\arc-work\re\libcocos2dcpp.so"
    with open(p, "rb") as f:
        data = f.read()
    for n in NEEDLES:
        b = n.encode("utf-8")
        cnt = data.count(b)
        print("   %-22s 出现 %d 次" % (n, cnt))
    print()
    print("=== 贴图名候选（difficulty_selector 附近的完整串）===")
    for m in re.finditer(rb"[ -~]{6,60}", data):
        s = m.group(0).decode("ascii", "replace")
        if "difficulty_selector" in s or re.search(r"^3-\d", s) or s in ("hidden", "1080_"):
            print("   %-60s @0x%x" % (s, m.start()))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--strings", action="store_true")
    args = ap.parse_args()
    if args.strings:
        scan_strings()
        return 0
    scan_disasm()
    scan_strings()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
