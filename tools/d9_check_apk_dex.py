# -*- coding: utf-8 -*-
"""核对两个 APK 里的 dex 情况：classes*.dex 是否存在、大小、是否含 com/arcpractice/PracticeUi。

用法：python tools/d9_check_apk_dex.py
"""
from __future__ import annotations

import pathlib
import sys
import zipfile

APKS = [pathlib.Path(a) for a in sys.argv[1:]] or [
    pathlib.Path(r"E:\arc-work\d1\host_v3_signed.apk"),
    pathlib.Path(r"E:\arc-work\d1\d6_signed.apk"),
    pathlib.Path(r"D:\arc-work\ui\arc_v2base_a8e056e8.apk"),
]
NEEDLES = [b"com/arcpractice/PracticeUi", b"com/arcpractice/AudioTools",
           b"com/arcpractice/PracticeGenerator"]


def main() -> int:
    for apk in APKS:
        print(f"== {apk}  ({apk.stat().st_size:,} B)")
        if not apk.is_file():
            print("   (缺文件)")
            continue
        with zipfile.ZipFile(apk) as z:
            dex = [i for i in z.infolist() if i.filename.startswith("classes") and
                   i.filename.endswith(".dex")]
            for i in sorted(dex, key=lambda x: x.filename):
                print(f"   {i.filename:16} {i.file_size:>12,} B")
            for i in sorted(dex, key=lambda x: x.filename):
                data = z.read(i.filename)
                hit = [n.decode() for n in NEEDLES if n in data]
                if hit:
                    print(f"     ^ {i.filename} 含: {hit}")
            so = [i for i in z.infolist() if i.filename.endswith("libarc_helper.so")]
            for i in so:
                print(f"   {i.filename}  {i.file_size:,} B")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
