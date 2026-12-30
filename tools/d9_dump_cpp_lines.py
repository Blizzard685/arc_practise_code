# -*- coding: utf-8 -*-
"""打印 C++ 源码里被 GBK 往返破坏的行（含 repr），供逐行重写。"""
from __future__ import annotations

import pathlib
import sys

TARGETS = {
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\AssetVirtualizer.cpp":
        [593, 594, 595, 596, 597, 598, 599, 1205, 1206, 1207, 1208, 1209, 1210, 1211, 1212,
         1213, 1214, 1215, 1216, 1217],
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\manager\custom_chart\CustomChartImporter.cpp":
        [102, 103, 104, 105, 1286, 1287, 1288, 1289],
}
OUT = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else
                   r"D:\vscode-Programs\ARC\evidence\d9_cpp_lines.txt")

rows = []
for name, nums in TARGETS.items():
    p = pathlib.Path(name)
    text = p.read_text(encoding="utf-8", errors="replace").split("\n")
    rows.append(f"===== {name}  (总行数 {len(text)})")
    for n in nums:
        rows.append(f"{n:5}: {text[n - 1]!r}" if n <= len(text) else f"{n:5}: (超出)")
OUT.write_text("\n".join(rows) + "\n", encoding="utf-8")
print("wrote", OUT)
