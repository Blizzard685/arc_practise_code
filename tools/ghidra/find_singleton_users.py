# -*- coding: utf-8 -*-
"""找"对同一基址寄存器同时读 +0x20 字节 和 +0x24 字"的函数 —— 即持有该单例的 getter。

背景：`0x1057FB0`（读 songs/songlist 的装载器）开头是

    ldrb w8, [x0, #0x20]      ; 已加载标志
    cbz  w8, load             ; 为零才走加载 ⇒ 幂等
    mov  w19, #-1             ; 已加载则直接返回 -1

它需要一个 x0 = 某个单例对象。那个对象一定有个 getter：常见的形态是

    ldr x0, [x0, #0x?...]     ; 或者从全局取
    ...

而"持有者"通常会**同时**用到 +0x20（标志）和 +0x24（计数/状态），
所以在整个代码段里找"对同一寄存器出现 ldrb/ldr [Xn,#0x20] 与 ldr [Xn,#0x24]"
的函数，就是候选 getter。

用法：
  python tools/ghidra/find_singleton_users.py --elf <so> [--off1 0x20] [--off2 0x24]
"""
from __future__ import annotations

import argparse
import struct
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402


def decode_ldr_imm(w: int):
    """LDR/LDRB/LDUR 形式：(rt, rn, imm, is_byte, is_store)；不是则 None。"""
    # LDRB (unsigned imm): 0x39400000 | imm12<<10 | rn<<5 | rt
    if (w & 0xFFC00000) == 0x39400000:
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF), True, False
    # LDR (unsigned imm, 64-bit): 0xF9400000
    if (w & 0xFFC00000) == 0xF9400000:
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF) * 8, False, False
    # LDR (unsigned imm, 32-bit): 0xB9400000
    if (w & 0xFFC00000) == 0xB9400000:
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF) * 4, False, False
    # STR (unsigned imm, 64-bit): 0xF9000000
    if (w & 0xFFC00000) == 0xF9000000:
        return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF) * 8, False, True
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--off1", default="0x20")
    ap.add_argument("--off2", default="0x24")
    args = ap.parse_args()

    off1 = int(args.off1, 16)
    off2 = int(args.off2, 16)
    blob, segs = read_elf(args.elf)

    hits = []
    for seg in segs:
        if not (seg.flags & 1):
            continue
        data = blob[seg.off:seg.off + seg.filesz]
        seen_a = {}
        seen_b = {}
        # 收集"哪个寄存器在哪个 pc 被以 off1/off2 访问"
        for off in range(0, len(data) - 3, 4):
            w = struct.unpack_from("<I", data, off)[0]
            d = decode_ldr_imm(w)
            if not d:
                continue
            rt, rn, imm, is_byte, is_store = d
            pc = seg.vaddr + off
            if imm == off1 and is_byte:
                seen_a.setdefault(rn, []).append(pc)
            if imm == off2:
                seen_b.setdefault(rn, []).append(pc)
        for rn, pcs_a in seen_a.items():
            if rn in seen_b:
                for pc in pcs_a:
                    hits.append((pc, rn, seen_b[rn][0]))

    hits.sort()
    print("同时访问 +0x%x(字节) 与 +0x%x 的位置共 %d 处：" % (off1, off2, len(hits)))
    for pc, rn, pc2 in hits[:40]:
        print("  0x%08x  (x%d)   另一处 0x%08x" % (pc, rn, pc2))
    if not hits:
        print("  （没有命中）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
