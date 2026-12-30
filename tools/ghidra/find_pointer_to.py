# -*- coding: utf-8 -*-
"""在 ELF 里找"某地址作为指针被存进数据"的位置（函数指针表 / 虚表）。

为什么需要：`0x105EEF8` 这个"读 songs/songlist 的装载器"**没有任何 bl 调用者**，
说明它是被**函数指针/虚表**调用的。AArch64 里 vtable 存的是**加基址后的绝对地址**，
而文件里的静态值通常是**链接期地址**（本库 imagebase = 0）或 0（靠 RELATIVE 重定位填）。

所以三种都要找：
  ① 数据段里直接出现的 8 字节小端值 == 目标地址（静态初始化过）
  ② 数据段里出现的 0（占位）+ 一条 R_AARCH64_RELATIVE 重定位指向目标 ⇒ 由加载器填
     （②的判据是"重定位偏移落在某个数据段内、目标 == 目标地址"）
  ③ 代码段里 `ADRP+ADD` 形成该地址（有些表是运行时构造的）

用法：
  python tools/ghidra/find_pointer_to.py --elf <so> --addr 0x105eef8
"""
from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402

READELF = r"D:\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-readelf.exe"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--addr", action="append", required=True, help="目标地址（可重复）")
    args = ap.parse_args()

    blob, segs = read_elf(args.elf)
    targets = set(int(a, 16) for a in args.addr)
    print("ELF = %s，目标 = %s" % (args.elf, ", ".join("0x%x" % t for t in sorted(targets))))

    # ① 数据段里的直接指针值
    print()
    print("① 数据段里直接存着该地址的位置：")
    found1 = 0
    for seg in segs:
        if seg.flags & 1:      # 只看非可执行段（数据）
            continue
        data = blob[seg.off:seg.off + seg.filesz]
        for tgt in targets:
            needle = struct.pack("<Q", tgt)
            start = 0
            while True:
                i = data.find(needle, start)
                if i < 0:
                    break
                print("   段内偏移 0x%x（vaddr 0x%x）= 0x%x" % (i, seg.vaddr + i, tgt))
                found1 += 1
                start = i + 1
    if not found1:
        print("   （没有）")

    # ② 重定位表里指向该地址的 RELATIVE 条目
    print()
    print("② R_AARCH64_RELATIVE 重定位指向该地址的条目：")
    try:
        out = subprocess.run([READELF, "-r", args.elf], capture_output=True, text=True,
                             errors="replace").stdout
    except OSError as e:
        print("   读不到重定位：%s" % e)
        out = ""
    found2 = 0
    for line in out.splitlines():
        m = re.match(r"^([0-9a-f]{16})\s+([0-9a-f]{16})\s+R_AARCH64_RELATIVE\s+([0-9a-f]+)\s*$",
                     line.strip())
        if not m:
            continue
        slot = int(m.group(1), 16)
        tgt = int(m.group(3), 16)
        if tgt in targets:
            # 槽位落在哪个段
            where = "?"
            for seg in segs:
                if seg.vaddr <= slot < seg.vaddr + seg.filesz:
                    where = ("数据段 vaddr=0x%x" % seg.vaddr) if not (seg.flags & 1) else \
                            ("代码段 vaddr=0x%x" % seg.vaddr)
            print("   槽位 0x%x（%s）→ 0x%x" % (slot, where, tgt))
            found2 += 1
            if found2 > 40:
                break
    if not found2:
        print("   （没有）")

    print()
    print("小结：①=%d ②=%d" % (found1, found2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
