# -*- coding: utf-8 -*-
"""C++ 源文件体检：去 BOM、断开被吃掉的换行、补 <list>。"""
from __future__ import annotations

import pathlib
import re

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\AssetVirtualizer.cpp")

CODE = (r"(?:std::|const|auto|if|for|while|return|struct|class|void|bool|int|size_t|"
        r"uint|namespace|template|extern|using|static|FileCache|ReadFile|g_|k[A-Z]|//)")
SPLIT = re.compile(r"^(?P<comment>\s*//.*?[^\s])\s{4,}(?P<code>" + CODE + r".*)$")


def main() -> int:
    text = PATH.read_text(encoding="utf-8-sig", errors="replace")
    had_bom = PATH.read_bytes()[:3] == b"\xef\xbb\xbf"
    lines = text.split("\n")
    out = []
    fixed = 0
    for i, line in enumerate(lines):
        m = SPLIT.match(line)
        if m and m.group("comment").count("//") == 1:
            indent = "    "
            if i + 1 < len(lines):
                nxt = lines[i + 1]
                indent = nxt[:len(nxt) - len(nxt.lstrip())] or indent
            out.append(m.group("comment"))
            out.append(indent + m.group("code"))
            fixed += 1
            print("  断开第 %d 行" % (i + 1))
        else:
            out.append(line)
    if not any(l.strip() == "#include <list>" for l in out):
        for i, l in enumerate(out):
            if l.strip() == "#include <limits>":
                out.insert(i + 1, "#include <list>")
                print("  补 #include <list>")
                break
    PATH.write_text("\n".join(out), encoding="utf-8", newline="\n")
    print("BOM: %s -> 去掉；断行修正 %d 处" % ("有" if had_bom else "无", fixed))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
