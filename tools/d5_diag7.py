# -*- coding: utf-8 -*-
"""直接打印变速后的 arc+arctap 行。"""
from __future__ import annotations

import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    text = z.read("assets/songs/arcahv/2.aff").decode("utf-8", "replace")
    out, st = D.transform_aff(text, 0.75)
    n = 0
    for raw in out.splitlines():
        if "arctap" in raw:
            print("OUT| %s" % raw)
            n += 1
            if n >= 5:
                break
    print("rewritten=%d of lines=%d" % (st.rewritten, st.lines))
    # 原谱对应行
    m = 0
    for raw in text.splitlines():
        if "arctap" in raw:
            print("IN | %s" % raw)
            m += 1
            if m >= 5:
                break
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
