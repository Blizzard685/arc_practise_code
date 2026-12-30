# -*- coding: utf-8 -*-
"""扫描 Java/C++ 源码里的乱码（GBK 控制台往返事故的残留）。

判据（任一命中即可疑）：
  1. 行内含"UTF-8 中文被当作 GBK 解过"的典型汉字组合（锛/銆/鐨/涓/鍑…）；
  2. 行内含私用区字符（U+E000–U+F8FF）或替换符 U+FFFD；
  3. 行内出现"汉字紧跟半角问号"（截断过的多字节序列）。

输出写到文件（UTF-8），便于直接留证。
用法：python tools/d9_scan_mojibake.py [输出文件]
"""
from __future__ import annotations

import pathlib
import re
import sys

ROOTS = [
    pathlib.Path(r"D:\vscode-Programs\ARC\ui\java"),
    pathlib.Path(r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src"),
]
SUFFIXES = (".java", ".cpp", ".hpp", ".h")
# 典型的"双重编码"残留字：UTF-8 三字节中文被按 GBK 双字节读出来的首字
GHOST = re.compile(
    "[锛銆鐨涓鍑娴鐢鏄浣犳垜浠鍦ㄥ彲浠ュ彧閭ｄ釜缁撴灉"
    "瑗胯矾鐐瑰嚮鐢熸垚鍒犻櫎鏂囦欢璇锋眰]"
)
PUA = re.compile("[\ue000-\uf8ff\ufffd]")
TRUNC = re.compile("[\u4e00-\u9fff]\\?")


def main() -> int:
    out_path = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(
        r"D:\vscode-Programs\ARC\evidence\d9_mojibake_scan.txt")
    lines_out = []
    total = 0
    for root in ROOTS:
        if not root.is_dir():
            lines_out.append(f"(缺目录) {root}")
            continue
        for p in sorted(root.rglob("*")):
            if not p.is_file() or p.suffix not in SUFFIXES:
                continue
            hits = []
            text = p.read_text(encoding="utf-8", errors="replace")
            for i, line in enumerate(text.splitlines(), 1):
                if GHOST.search(line) or PUA.search(line) or TRUNC.search(line):
                    hits.append((i, line.strip()))
            if hits:
                lines_out.append(f"== {p} : {len(hits)} 行可疑")
                for i, line in hits[:20]:
                    lines_out.append(f"   {i}: {line[:110]}")
                total += len(hits)
    lines_out.append(f"可疑行合计 {total}")
    out_path.write_text("\n".join(lines_out) + "\n", encoding="utf-8")
    print("wrote", out_path, "suspicious:", total)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
