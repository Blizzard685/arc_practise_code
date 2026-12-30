#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""find_pointer_to.py（纯 Python 版）—— 在 .rela.dyn / .data.rel.ro / .data 里找
"哪个位置存了这个地址"。

为什么需要（B3 实测踩到）：有些字符串（如 `layouts/dialog/Dialog.csb`）在代码里
**没有 ADRP+ADD 引用**（`find_addr_refs.py` 命中 0 处）—— 它们是被**数据表**
（指针数组 / vtable / 静态注册表）引用的。这类引用在 ELF 里表现为：
  · `.rela.dyn` 里的一条 `R_AARCH64_RELATIVE`（r_offset=存放位置，r_addend=目标地址）
  · 或者 `.data.rel.ro` / `.data` 里直接写成"链接期虚拟地址"的 8 字节

本工具两种都查，并把"存放位置"换算成 VA 报出来。

用法:
  python find_pointer_to.py 0x579776                  # 查谁存了这个地址
  python find_pointer_to.py 0x579776 --raw            # 顺便在原始文件里暴力搜 8 字节小端
"""
import argparse
import struct
import sys
from pathlib import Path

DEFAULT_SO = Path(r"D:\arc-work\re\libcocos2dcpp.so")


def parse_phdrs(data):
    e_phoff = struct.unpack_from("<Q", data, 0x20)[0]
    e_phentsize = struct.unpack_from("<H", data, 0x36)[0]
    e_phnum = struct.unpack_from("<H", data, 0x38)[0]
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr = struct.unpack_from("<QQ", data, off + 0x08)
        p_filesz = struct.unpack_from("<Q", data, off + 0x20)[0]
        if p_type == 1:  # PT_LOAD
            segs.append((p_offset, p_vaddr, p_filesz, p_flags))
    return segs


def off_to_va(segs, offset):
    for p_offset, p_vaddr, p_filesz, _ in segs:
        if p_offset <= offset < p_offset + p_filesz:
            return p_vaddr + (offset - p_offset)
    return None


def va_to_off(segs, va):
    for p_offset, p_vaddr, p_filesz, _ in segs:
        if p_vaddr <= va < p_vaddr + p_filesz:
            return p_offset + (va - p_vaddr)
    return None


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("target", help="目标地址，如 0x579776")
    ap.add_argument("--so", default=str(DEFAULT_SO))
    ap.add_argument("--raw", action="store_true", help="同时在整文件里暴力搜 8 字节小端")
    args = ap.parse_args(argv)

    so = Path(args.so)
    data = so.read_bytes()
    segs = parse_phdrs(data)
    target = int(args.target, 16)

    # ---- 1) 段表（自检用） ----
    print("PT_LOAD 段:")
    for p_offset, p_vaddr, p_filesz, flags in segs:
        kind = "R" + ("X" if flags & 1 else "-") + ("W" if flags & 2 else "-")
        print("   vaddr=0x%08x off=0x%08x filesz=0x%x %s" % (p_vaddr, p_offset, p_filesz, kind))

    # ---- 2) .rela.dyn 里的引用 ----
    # 用节表找 .rela.dyn 更稳；这里直接扫段内所有 {r_offset, r_info, r_addend}
    hits_rela = []
    for p_offset, p_vaddr, p_filesz, _ in segs:
        blob = data[p_offset:p_offset + p_filesz]
        for i in range(0, len(blob) - 24 + 1, 8):
            r_offset, r_info, r_addend = struct.unpack_from("<QQQ", blob, i)
            r_type = r_info & 0xFFFFFFFF
            if r_addend == target and r_type in (1027, 1025, 1024):  # RELATIVE / GLOB_DAT / ABS64
                where_va = off_to_va(segs, p_offset + i + 8 * 0)  # r_offset 字段本身的位置
                hits_rela.append((r_offset, r_type, off_to_va(segs, p_offset + i)))
    print()
    print("=== .rela.dyn 里 addend == 目标 的条目：%d 条 ===" % len(hits_rela))
    for r_offset, r_type, entry_va in hits_rela[:40]:
        print("   存放位置(VA)=0x%08x   条目位置(VA)=0x%08x   type=%d" % (r_offset, entry_va or 0, r_type))

    # ---- 3) 数据段里的裸指针 ----
    needle = struct.pack("<Q", target)
    hits_raw = []
    if args.raw:
        start = 0
        while True:
            k = data.find(needle, start)
            if k < 0:
                break
            hits_raw.append(k)
            start = k + 1
    print()
    print("=== 数据里的裸 8 字节指针：%d 处 ===" % len(hits_raw))
    for k in hits_raw[:40]:
        va = off_to_va(segs, k)
        kind = ""
        if va is not None:
            for p_offset, p_vaddr, p_filesz, flags in segs:
                if p_vaddr <= va < p_vaddr + p_filesz:
                    kind = "W" if flags & 2 else ("X" if flags & 1 else "R")
        print("   文件偏移 0x%08x -> VA %s  (段属性 %s)" % (k, ("0x%08x" % va) if va else "非映射", kind or "?"))

    if not hits_rela and not hits_raw:
        print()
        print("[i] 该地址没有任何数据引用 => 只可能被代码用非 ADRP+ADD 方式寻址，")
        print("    或者根本是死字符串（未被引用）。下一步：用 rg 在 text.disasm.txt 里")
        print("    搜该地址的十六进制立即数，或用 find_addr_refs.py 复查。")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
