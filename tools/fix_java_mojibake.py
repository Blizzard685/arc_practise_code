# -*- coding: utf-8 -*-
"""修复 Java 源码里被 GBK 控制台往返破坏的中文（乱码）。

原理：UTF-8 的中文被当成 GBK 解码后，再存回 UTF-8，形成"双重编码"。
反向做一遍就能还原：line.encode('gbk').decode('utf-8')。
只在整行都能成功往返时才替换，避免误伤正常内容。
"""
from __future__ import annotations

import pathlib

FILES = [
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeUi.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\AudioTools.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\SpeedTransform.java",
]


def repair_line(line: str) -> str:
    if not any("\u4e00" <= ch <= "\u9fff" for ch in line):
        return line
    try:
        fixed = line.encode("gbk").decode("utf-8")
    except (UnicodeEncodeError, UnicodeDecodeError):
        return line
    return fixed if fixed != line else line


def main() -> int:
    total = 0
    for name in FILES:
        p = pathlib.Path(name)
        if not p.is_file():
            continue
        lines = p.read_text(encoding="utf-8-sig", errors="replace").split("\n")
        out = []
        changed = 0
        for i, line in enumerate(lines):
            fixed = repair_line(line)
            if fixed != line:
                changed += 1
                if changed <= 3:
                    print("  %s:%d  %s  ->  %s" % (p.name, i + 1, line.strip()[:50],
                                                   fixed.strip()[:50]))
            out.append(fixed)
        if changed:
            p.write_text("\n".join(out), encoding="utf-8", newline="\n")
        print("%s: 修 %d 行" % (p.name, changed))
        total += changed
    print("合计 %d 行" % total)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
