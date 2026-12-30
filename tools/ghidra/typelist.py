#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""typelist.py —— 抽出本库里"看起来像 Itanium 类型名"的独立串（len+Name 形式）。

本库特点：类型名字符串**不带 _ZTS 前缀**，就是 "12GameTimeline" 这种。
输出 TSV: VA \t name \t 是否有 .data.rel.ro 指针(即真有 typeinfo)
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from elfutil import Elf   # noqa

OUT = Path(r"D:\vscode-Programs\ARC\tools\re-notes\typenames.txt")
PAT = re.compile(rb"\x00(\d{1,3})([A-Za-z_][A-Za-z0-9_]{2,60})\x00")


def main():
    e = Elf()
    rows = []
    for m in PAT.finditer(e.data):
        ln = int(m.group(1))
        nm = m.group(2)
        if len(nm) != ln:
            continue
        va = e.off2va(m.start() + 1)
        if va is None:
            continue
        sec = e.sec_of(va)
        if not sec or sec["name"] not in (".rodata",):
            continue
        rows.append((va, nm.decode()))
    print("候选类型名 %d 个" % len(rows))
    with open(OUT, "w", encoding="utf-8") as f:
        for va, nm in rows:
            f.write("0x%08x\t%s\n" % (va, nm))
    print("-> %s" % OUT)


if __name__ == "__main__":
    main()
