#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dump_strings.py —— 把 .rodata/.data.rel.ro 里的可打印串连 VA 一起导出，便于 grep。"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from elfutil import Elf   # noqa

OUT = Path(r"D:\vscode-Programs\ARC\tools\re-notes\strings_va.txt")


def main():
    e = Elf()
    lines = []
    for s in e.shdrs:
        if s["name"] not in (".rodata", ".data.rel.ro", ".data", ".dynstr"):
            continue
        blob = e.data[s["off"]:s["off"] + s["size"]]
        for m in re.finditer(rb"[\x20-\x7e]{4,}", blob):
            va = s["addr"] + m.start()
            lines.append("0x%08x %s %s" % (va, s["name"], m.group().decode("ascii")))
    OUT.write_text("\n".join(lines), encoding="utf-8")
    print("wrote %d strings -> %s" % (len(lines), OUT))


if __name__ == "__main__":
    main()
