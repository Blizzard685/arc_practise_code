# -*- coding: utf-8 -*-
"""删掉 PracticeUi.java 里已被 refresh 取代的 applyRangeForMode，并修掉 Session 注释。

之前那次替换没匹配上（工具报 "old_string was not found"），所以这里按行号定位删除 ——
注意第 262 行里的字符串是 "（共 " + total + " 个物件）"，我上一次写成了"个物件）"，
漏了括号位置，导致匹配失败。这次用行号，避免再被空白/括号细节绊住。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeUi.java")


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")
    start = None
    for i, ln in enumerate(lines):
        if "private static void applyRangeForMode(" in ln:
            start = i
            break
    if start is None:
        print("找不到 applyRangeForMode")
        return 1
    # 往上找方法前的 javadoc 起始 "/**"
    doc = start
    while doc > 0 and not lines[doc].strip().startswith("/**"):
        doc -= 1
    # 往下找方法结束（缩进 4 空格的 "}"）
    end = None
    for j in range(start, len(lines)):
        if lines[j] == "    }":
            end = j
            break
    if end is None:
        print("找不到方法结束")
        return 1
    print("删除第 %d..%d 行" % (doc + 1, end + 1))
    print("  首行:", lines[doc])
    print("  末行:", lines[end])
    # 连同其后的一个空行一起删，避免留下连续空行
    tail = end + 1
    if tail < len(lines) and lines[tail].strip() == "":
        tail += 1
    new_lines = lines[:doc] + lines[tail:]
    PATH.write_text("\n".join(new_lines), encoding="utf-8", newline="\n")
    print("已写出")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
