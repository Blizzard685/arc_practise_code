# -*- coding: utf-8 -*-
"""打印 PracticeGenerator.java 指定行（含 repr，便于看清私用区/半角问号等坏字符）。"""
from __future__ import annotations

import pathlib
import sys

P = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")
LINES = [64, 65, 66, 67, 80, 115, 135, 171, 263, 390, 396, 453, 539, 636, 688]
OUT = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else
                   r"D:\vscode-Programs\ARC\evidence\d9_gen_lines.txt")

text = P.read_text(encoding="utf-8", errors="replace").split("\n")
rows = [f"总行数 {len(text)}"]
for n in LINES:
    if n <= len(text):
        rows.append(f"{n:4}: {text[n - 1]!r}")
    else:
        rows.append(f"{n:4}: (超出)")
OUT.write_text("\n".join(rows) + "\n", encoding="utf-8")
print("wrote", OUT)
