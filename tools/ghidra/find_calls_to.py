# -*- coding: utf-8 -*-
"""按**签名字节**在 .so 里定位函数（模块自己就是这么找引擎函数的）。

用途：B1 要问"谁调用了难度筛选函数（= 引擎重建曲目列表的地方）"。
  模块的签名 `kSigSonglistDifficultyFilter` = FF 83 03 D1 FD 7B 08 A9 FC 6F 09 A9 FA 67 0A A9
  先按它定位函数入口，再用"ADRP+ADD 不适用、但 BL 是相对偏移"这一事实：
  AArch64 的 `bl` 是 **26 位有符号相对偏移**，所以只要知道目标地址，
  就能扫全代码段找出"哪些指令 bl 到了它"。

用法：
  python tools/ghidra/find_calls_to.py --so <so> --sig "FF8303D1FD7B08A9FC6F09A9FA670AA9"
  python tools/ghidra/find_calls_to.py --so <so> --target 0x00a1b2c3
"""
from __future__ import annotations

import argparse
import struct
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402


def scan_bl(blob: bytes, segs, target: int, limit: int = 60):
    """找所有 `bl target` 的调用点（26 位相对偏移）。"""
    hits = []
    for seg in segs:
        if not (seg.flags & 1):
            continue
        data = blob[seg.off:seg.off + seg.filesz]
        for off in range(0, len(data) - 3, 4):
            w = struct.unpack_from("<I", data, off)[0]
            if (w & 0xFC000000) != 0x94000000:      # BL
                continue
            imm = w & 0x03FFFFFF
            if imm & (1 << 25):
                imm -= 1 << 26
            pc = seg.vaddr + off
            if pc + (imm << 2) == target:
                hits.append(pc)
                if len(hits) >= limit:
                    return hits
    return hits


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--so", required=True)
    ap.add_argument("--sig", default="", help="函数序言签名的十六进制串（定位函数入口）")
    ap.add_argument("--target", default="", help="直接给目标函数地址（跳过签名定位）")
    ap.add_argument("--limit", type=int, default=60)
    args = ap.parse_args()

    blob, segs = read_elf(args.so)

    target = None
    if args.sig:
        sig = bytes.fromhex(args.sig)
        for seg in segs:
            if not (seg.flags & 1):
                continue
            data = blob[seg.off:seg.off + seg.filesz]
            idx = data.find(sig)
            if idx >= 0:
                target = seg.vaddr + idx
                print("签名命中：0x%08x（段 vaddr=0x%x + 0x%x）" % (target, seg.vaddr, idx))
                break
        if target is None:
            print("签名没有命中")
            return 2
    if args.target:
        target = int(args.target, 16)

    if target is None:
        print("需要 --sig 或 --target")
        return 2

    hits = scan_bl(blob, segs, target, args.limit)
    print()
    print("调用 0x%08x 的位置共 %d 处：" % (target, len(hits)))
    for pc in hits:
        print("  0x%08x" % pc)
    return 0


if __name__ == "__main__":
    sys.exit(main())
