# -*- coding: utf-8 -*-
"""修 OggEncoder.cpp 第 33 行：中文注释被 GBK 往返吃掉换行，kSlots 定义落在注释里。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\OggEncoder.cpp")
LINE = 33
NEW = ("// 同一时刻只允许少量编码任务（面板是串行生成），用固定槽位省掉句柄表。\n"
       "constexpr int kSlots = 2;")


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")
    print("原第 %d 行: %r" % (LINE, lines[LINE - 1][:80]))
    lines[LINE - 1] = NEW
    PATH.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print("已修复")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
