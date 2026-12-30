# -*- coding: utf-8 -*-
"""D6-2 命名函数自测：往返一致性。"""
from __future__ import annotations

import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d6_pack as P

CASES = [
    ("BrandNewWorld", "FTR", "t", 0, 35000, 0.75),
    ("BrandNewWorld", "FTR", "n", 1, 120, 0.90),
    ("A_Thing_With_Underscores", "BYD", "t", 1234, 56789, 0.50),
    ("孤星", "PRS", "n", 5, 200, 0.85),
]


def main() -> int:
    bad = 0
    for c in CASES:
        name = P.slice_name(*c)
        back = P.parse_slice_name(name)
        got = (back["title"], back["diff"], back["mode"], back["start"],
               back["end"], back["speed"])
        ok = got == c
        bad += 0 if ok else 1
        print("%-58s %s" % (name, "[OK]" if ok else "[FAIL] -> %s" % (got,)))
    # 包名（ZIP 文件名）不能含非 ASCII
    stem = P.package_stem("arcahv", 2, "t", 0, 30000, 0.75)
    ascii_ok = stem.isascii()
    print("%-58s %s" % (stem, "[OK] ASCII" if ascii_ok else "[FAIL] 非 ASCII"))
    bad += 0 if ascii_ok else 1
    print("失败 %d 项" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
