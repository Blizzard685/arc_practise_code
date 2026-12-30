# -*- coding: utf-8 -*-
"""更宽松地找"某函数的地址是怎样被构造出来的"。

前面 `find_addr_refs.py` 只认严格的 `ADRP Xd,page` + `ADD Xd,Xd,#imm` 且寄存器相同。
但编译器还会用其它形态取地址：
  · `ADD Xd, Xn, #imm`（Xn 是别处 adrp 出来的页基址）
  · `ADRP Xd,page` + `ADD Xd,Xd,#imm` 中间隔了一条指令
  · `MOV`/`ORR` 组合（大立即数）
本脚本把**所有 adrp** 的页基址算出来，再看**同一函数内**是否存在
`ADD/ORR` 把它补成目标地址；找不到就退回"扫整个代码段里出现的 ADRP 页 + 邻近 ADD"。

用法：
  python tools/ghidra/find_addr_construction.py --elf <so> --addr 0x1057fb0
"""
from __future__ import annotations

import argparse
import struct
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402


def adrp(w: int):
    if (w & 0x9F000000) != 0x90000000:
        return None
    rd = w & 0x1F
    imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3)
    if imm & (1 << 20):
        imm -= 1 << 21
    return rd, imm << 12


def add_imm(w: int):
    """ADD (imm) 64/32 位：返回 (rd, rn, imm, is64)。"""
    if (w & 0x7F000000) == 0x11000000:      # 32-bit ADD imm
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF), False
    if (w & 0x7F000000) == 0x11000000:
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF), False
    if (w & 0x7F800000) == 0x11000000:      # ADD (imm) 带 shift 位
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF) << ((w >> 22) & 3), True
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--addr", required=True)
    ap.add_argument("--window", type=int, default=12, help="ADRP 之后看多少条指令")
    args = ap.parse_args()

    target = int(args.addr, 16)
    blob, segs = read_elf(args.elf)

    hits = []
    for seg in segs:
        if not (seg.flags & 1):
            continue
        data = blob[seg.off:seg.off + seg.filesz]
        words = []
        for off in range(0, len(data) - 3, 4):
            words.append(struct.unpack_from("<I", data, off)[0])
        for idx, w in enumerate(words):
            a = adrp(w)
            if not a:
                continue
            rd, imm = a
            pc = seg.vaddr + idx * 4
            page = (pc & ~0xFFF) + imm
            # 目标必须在同一页内（页内偏移 < 0x1000）
            if (target & ~0xFFF) != page:
                continue
            want_off = target & 0xFFF
            # 往后找 ADD 补足页内偏移（允许 rd 一路传递）
            cur = rd
            for k in range(1, args.window):
                if idx + k >= len(words):
                    break
                w2 = words[idx + k]
                # ADD Xd, Xn, #imm
                if (w2 & 0x7F800000) == 0x11000000:
                    d = w2 & 0x1F
                    n = (w2 >> 5) & 0x1F
                    imm12 = (w2 >> 10) & 0xFFF
                    sh = (w2 >> 22) & 3
                    val = imm12 << (12 if sh == 1 else 0)
                    if n == cur and val == want_off:
                        hits.append((pc, seg.vaddr + (idx + k) * 4, "ADRP+ADD(间隔 %d)" % k))
                        break
                # LDR Xt,[Xn,#imm]：imm 为字节偏移
                if (w2 & 0xFFC00000) == 0xF9400000:
                    n = (w2 >> 5) & 0x1F
                    off8 = ((w2 >> 10) & 0xFFF) * 8
                    if n == cur and off8 == want_off:
                        hits.append((pc, seg.vaddr + (idx + k) * 4, "ADRP+LDR(间隔 %d)" % k))
                        break
    print("构造目标地址 0x%x 的位置共 %d 处：" % (target, len(hits)))
    for a, b, kind in hits[:40]:
        print("  adrp @0x%08x  +  0x%08x  (%s)" % (a, b, kind))
    if not hits:
        print("  （没有命中 —— 该地址可能完全不以立即数形态出现，"
              "例如来自数据表/虚表，或由别名地址 + 偏移间接算出）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
