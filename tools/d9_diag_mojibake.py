# -*- coding: utf-8 -*-
"""诊断：为什么 fix_java_mojibake 的 GBK 往返修不了这些行。"""
from __future__ import annotations

import pathlib

P = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")
lines = P.read_text(encoding="utf-8", errors="replace").split("\n")
for n in (64, 539, 636):
    line = lines[n - 1]
    print(f"--- 第 {n} 行")
    print("  raw   :", line.strip()[:100])
    print("  codes :", " ".join(f"U+{ord(c):04X}" for c in line.strip()[:24]))
    try:
        b = line.encode("gbk")
        print("  gbk 编码 OK,", len(b), "bytes")
        try:
            print("  ->utf8:", b.decode("utf-8").strip()[:100])
        except UnicodeDecodeError as e:
            print("  ->utf8 失败:", e)
            print("  latin1:", b.decode("latin-1").strip()[:100])
    except UnicodeEncodeError as e:
        print("  gbk 编码失败:", e)
