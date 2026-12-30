# -*- coding: utf-8 -*-
"""按行号修掉被控制台编码破坏的那一行 Java 源码。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")
LINE_NO = 521
NEW = '            if (picked.isEmpty()) throw new IOException("这个区间里没有物件");'


def main() -> int:
    lines = PATH.read_text(encoding="utf-8-sig").split("\n")
    print("原第 %d 行: %r" % (LINE_NO, lines[LINE_NO - 1]))
    lines[LINE_NO - 1] = NEW
    PATH.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print("新第 %d 行: %r" % (LINE_NO, NEW))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
