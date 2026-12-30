#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dump_vtable.py —— 还原一个 C++ vtable 的**真实函数地址**（本库专用）。

为什么需要（B3 实测）：
  本库是 PIC 的 `.so`，vtable 里的函数指针在**文件里是 0**，真值写在 `.rela.dyn` 的
  `R_AARCH64_RELATIVE` 重定位里（r_offset = 槽位地址，r_addend = 函数 VA）。
  所以直接按地址读文件只会得到一片 0 —— 必须合并重定位才看得到接口。

用法:
  python dump_vtable.py --typeinfo-slot 0x1ab8390            # 已知 typeinfo 槽
  python dump_vtable.py --name DialogLayer                   # 由类名自动找 typeinfo 槽
  python dump_vtable.py --name DialogLayer --count 30        # 只看前 30 槽
"""
import argparse
import struct
import sys
from pathlib import Path

SO = Path(r"D:\arc-work\re\libcocos2dcpp.so")
TEXT_LO, TEXT_HI = 0x777000, 0x1A328E4
REL_OFF, REL_SIZE = 0x87F60, 0x2D8E50   # .rela.dyn（本库固定；换库要重算）


def va2off(va):
    if va < 0x1A42440:
        return va
    if va < 0x1B67F70:
        return va - 0x1A46440 + 0x1A42440
    return va - 0x1B67F70 + 0x1B5FF70


def load_relocs(data):
    """返回 {r_offset: r_addend}（只收 RELATIVE 类）。"""
    out = {}
    for i in range(0, REL_SIZE, 24):
        r_offset, r_info, r_addend = struct.unpack_from("<QQQ", data, REL_OFF + i)
        r_type = r_info & 0xFFFFFFFF
        if r_type in (1027, 1025, 1024):     # RELATIVE / GLOB_DAT / ABS64
            out[r_offset] = r_addend
    return out


def find_typeinfo_slot(data, class_name):
    """按类名找 vtable 里的 typeinfo 槽（addend == typeinfo 名字的 VA）。"""
    needle = class_name.encode()
    positions = []
    start = 0
    while True:
        k = data.find(needle, start)
        if k < 0:
            break
        # 名字必须以长度前缀开头（Itanium：<len><name>），且前面是数字
        if k >= 1 and data[k - 1:k].isdigit():
            positions.append(k)
        start = k + 1
    if not positions:
        return None, []
    relocs = load_relocs(data)
    slots = [off for off, addend in relocs.items() if addend in positions]
    return (slots[0] if slots else None), positions


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--typeinfo-slot", default=None, help="vtable 里 typeinfo 槽的地址（VA）")
    ap.add_argument("--name", default=None,
                    help="类名；会同时按 '<len><name>'（Itanium 全名）与裸名字搜")
    ap.add_argument("--count", type=int, default=24)
    args = ap.parse_args(argv)

    data = SO.read_bytes()
    relocs = load_relocs(data)

    slot = int(args.typeinfo_slot, 16) if args.typeinfo_slot else None
    if slot is None:
        if not args.name:
            print(__doc__)
            return 1
        # Itanium ABI：typeinfo 里指向的是**带长度前缀**的名字，如 "11DialogLayer"。
        # 所以两种都搜：先搜 <len><name>，再搜裸名字。
        candidates = []
        for n in range(1, 64):
            full = ("%d%s" % (n, args.name)).encode()
            k = data.find(full)
            while k >= 0:
                candidates.append(k)
                k = data.find(full, k + 1)
        bare = data.find(args.name.encode())
        while bare >= 0:
            candidates.append(bare)
            bare = data.find(args.name.encode(), bare + 1)
        if not candidates:
            print("[x] 库里没有 %r 这个名字" % args.name)
            return 2
        slots = [off for off, addend in relocs.items() if addend in candidates]
        print("名字候选位置: %s" % [hex(c) for c in sorted(set(candidates))[:8]])
        if not slots:
            print("[x] 没有指向该名字的重定位 => 这个类可能没有 vtable（或无 RTTI）")
            return 3
        slot = slots[0]
        print("typeinfo 槽 = 0x%x" % slot)

    vtable = slot + 8
    print("vtable = 0x%x（前 %d 槽，已合并重定位）" % (vtable, args.count))
    print()
    for i in range(args.count):
        addr = vtable + i * 8
        val = relocs.get(addr, 0)
        kind = ".text" if TEXT_LO <= val < TEXT_HI else ("(数据/0)" if val else "(空)")
        print("   [%2d] @0x%08x -> 0x%08x %s" % (i, addr, val, kind))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
