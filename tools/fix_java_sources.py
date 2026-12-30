# -*- coding: utf-8 -*-
"""修掉 PowerShell 回写造成的 BOM 与乱码（Java 源文件）。"""
from __future__ import annotations

import pathlib
import re

FIX = {
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java": [
        (r'"这个区间里没有物.*?\);', '"这个区间里没有物件");'),
    ],
}


def main() -> int:
    for path, fixes in FIX.items():
        p = pathlib.Path(path)
        text = p.read_text(encoding="utf-8-sig")           # 去掉 BOM
        for pattern, repl in fixes:
            new = re.sub(pattern, repl, text)
            if new != text:
                print("修正 %s ← %s" % (p.name, pattern))
                text = new
        p.write_text(text, encoding="utf-8", newline="\n")  # 不带 BOM
        print("写出 %s（%d 字节，无 BOM）" % (p.name, p.stat().st_size))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
