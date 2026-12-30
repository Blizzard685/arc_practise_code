# -*- coding: utf-8 -*-
"""修 Java 侧的双倍平移 bug：被选中的 tap 只能平移 -t0。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

OLD = "                out.append(shiftLine(raw, (n == null ? 0 : n.start) - t0)).append('\\n');"
NEW = ("                // shiftLine 是\"在当前时刻上再加 dt\"，而当前时刻就是 n.start，\n"
       "                // 所以只能传 -t0；传 n.start - t0 会平移两倍（实测出现双倍时刻的 tap）。\n"
       "                out.append(shiftLine(raw, -t0)).append('\\n');")


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if OLD not in text:
        print("!! 没找到目标行，未改动")
        return 1
    PATH.write_text(text.replace(OLD, NEW), encoding="utf-8", newline="\n")
    print("已修复双倍平移")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
