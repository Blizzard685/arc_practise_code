# -*- coding: utf-8 -*-
"""AArch64 ELF：按 **程序头** 建立"文件偏移 ↔ 虚拟地址"映射，再扫 ADRP+ADD 引用。

为什么需要（实测踩坑）：
  第一版直接把文件偏移当虚拟地址扫，**一处都没命中** —— 因为段的 vaddr 不是 0，
  而且文件里的字符串未必在它自己的 vaddr 上（.rodata 与 .text 是两段）。
  所以必须先解析 ELF program header。

用法：
  python tools/ghidra/find_addr_refs.py --elf D:\\arc-work\\re\\libcocos2dcpp.so --addr 0x635615
  # 自检：不给 --addr 时只打印段表
"""
from __future__ import annotations

import argparse
import struct
import sys


class Segment:
    def __init__(self, off: int, vaddr: int, filesz: int, memsz: int, flags: int):
        self.off = off
        self.vaddr = vaddr
        self.filesz = filesz
        self.memsz = memsz
        self.flags = flags

    def vaddr_to_off(self, va: int):
        if self.vaddr <= va < self.vaddr + self.filesz:
            return self.off + (va - self.vaddr)
        return None

    def off_to_vaddr(self, off: int):
        if self.off <= off < self.off + self.filesz:
            return self.vaddr + (off - self.off)
        return None

    def __repr__(self):
        kind = "R" + ("X" if self.flags & 1 else "-") + ("W" if self.flags & 2 else "-")
        return "seg vaddr=0x%08x off=0x%08x filesz=0x%x %s" % (
            self.vaddr, self.off, self.filesz, kind)


def read_elf(path: str):
    with open(path, "rb") as f:
        blob = f.read()
    if blob[:4] != b"\x7fELF":
        raise SystemExit("不是 ELF 文件")
    is64 = blob[4] == 2
    if not is64:
        raise SystemExit("只支持 ELF64")
    little = blob[5] == 1
    if not little:
        raise SystemExit("只支持小端")
    e_phoff = struct.unpack_from("<Q", blob, 0x20)[0]
    e_phentsize = struct.unpack_from("<H", blob, 0x36)[0]
    e_phnum = struct.unpack_from("<H", blob, 0x38)[0]
    segs = []
    for i in range(e_phnum):
        base = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", blob, base)[0]
        if p_type != 1:      # PT_LOAD
            continue
        p_flags = struct.unpack_from("<I", blob, base + 4)[0]
        p_offset = struct.unpack_from("<Q", blob, base + 8)[0]
        p_vaddr = struct.unpack_from("<Q", blob, base + 16)[0]
        p_filesz = struct.unpack_from("<Q", blob, base + 32)[0]
        p_memsz = struct.unpack_from("<Q", blob, base + 40)[0]
        segs.append(Segment(p_offset, p_vaddr, p_filesz, p_memsz, p_flags))
    return blob, segs


def decode_adrp(w: int):
    if (w & 0x9F000000) != 0x90000000:
        return None
    rd = w & 0x1F
    immlo = (w >> 29) & 0x3
    immhi = (w >> 5) & 0x7FFFF
    imm = (immhi << 2) | immlo
    if imm & (1 << 20):
        imm -= 1 << 21
    return rd, imm << 12


def decode_add_imm(w: int):
    if (w & 0xFF000000) != 0x91000000:
        return None
    if ((w >> 22) & 0x3) != 0:
        return None
    return (w & 0x1F), ((w >> 5) & 0x1F), ((w >> 10) & 0xFFF)


def scan_exec(blob: bytes, segs, targets, limit: int):
    hits = []
    for seg in segs:
        if not (seg.flags & 1):        # 只看可执行段
            continue
        data = blob[seg.off:seg.off + seg.filesz]
        n = len(data) - 7
        for off in range(0, n, 4):
            w0 = struct.unpack_from("<I", data, off)[0]
            adrp = decode_adrp(w0)
            if adrp is None:
                continue
            rd, imm = adrp
            pc = seg.vaddr + off
            page = (pc & ~0xFFF) + imm
            w1 = struct.unpack_from("<I", data, off + 4)[0]
            add = decode_add_imm(w1)
            if add is None:
                continue
            ard, arn, imm12 = add
            if ard != rd or arn != rd:
                continue
            addr = page + imm12
            if addr in targets:
                hits.append((pc, addr))
                if limit and len(hits) >= limit:
                    return hits
    return hits


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--addr", action="append", default=[], help="目标虚拟地址，可重复")
    ap.add_argument("--limit", type=int, default=40)
    ap.add_argument("--dump-strings", default="", help="把某地址处的 C 字符串读出来（调试用）")
    args = ap.parse_args()

    blob, segs = read_elf(args.elf)
    print("ELF = %s" % args.elf)
    for s in segs:
        print("  " + repr(s))

    if args.dump_strings:
        va = int(args.dump_strings, 16)
        for seg in segs:
            off = seg.vaddr_to_off(va)
            if off is not None:
                end = blob.find(b"\x00", off, off + 200)
                print("  @0x%x = %r" % (va, blob[off:end].decode("ascii", "replace")))
                break

    if not args.addr:
        return 0

    targets = set(int(a, 16) for a in args.addr)
    print()
    hits = scan_exec(blob, segs, targets, args.limit)
    print("ADRP+ADD 引用命中 %d 处：" % len(hits))
    for pc, addr in hits:
        print("  pc=0x%08x  ->  0x%08x" % (pc, addr))
    if not hits:
        print("  （没有命中；该地址可能只在数据表里被引用，或用了非 ADRP+ADD 的寻址）")
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
