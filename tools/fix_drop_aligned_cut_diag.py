# -*- coding: utf-8 -*-
"""删掉 AudioTools.java 里未被调用的 `diagnoseAlignedCut` / `ALIGN_MAX_MS`。

它是我做 D6 无缝循环时加的"只报告不进渲染"的诊断方法；决定把方案交给需求方拍板之后，
它就成了生产代码里的死代码 —— 结论与实测数字都留在
`tools/d6_loop_probe.py`（PC 侧实现）与 `计划A-无需反汇编.md` A7 里，不用留在 Java。

用 Python 改写，避免 PowerShell 的 GBK 往返破坏源码。
"""
from __future__ import annotations

import pathlib
import re

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\AudioTools.java")

START = "    /** 切割点对齐的搜索范围：末端前后各 30ms。 */\n"
END_MARK = "\n    /**\n     * 直接变速（磁带式）"


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    i = text.find(START)
    if i < 0:
        print("找不到 ALIGN_MAX_MS 起始注释")
        return 1
    j = text.find(END_MARK, i)
    if j < 0:
        print("找不到结束标记（直接变速的注释）")
        return 1
    removed = text[i:j]
    print("将删除 %d 字符，起始行: %s" % (len(removed), removed.splitlines()[0]))
    print("结束前最后一行: %s" % removed.rstrip().splitlines()[-1])
    if "diagnoseAlignedCut" not in removed or "alignLoopCut" in removed.replace("diagnoseAlignedCut", ""):
        print("内容校验失败，未写入")
        return 1
    PATH.write_text(text[:i] + text[j + 1:], encoding="utf-8", newline="\n")
    print("已写出")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
