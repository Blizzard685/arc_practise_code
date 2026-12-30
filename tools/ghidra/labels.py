#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""labels.py —— 用 .dynsym 给 VA 打标签（只需动态符号，strip 库也有 4000+ 导出符号）。

用法:
  python tools/ghidra/labels.py 0x1b2bd60 0x1b2bd80 ...   # 逐个地址查最近符号
  python tools/ghidra/labels.py --region 0x1b2bd40 0x1b2be00   # 按 8 字节 dump 并打标签
"""
import bisect
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from elfutil import Elf  # noqa

_syms = None


def syms():
    global _syms
    if _syms is not None:
        return _syms
    e = Elf()
    d = e.data
    dynsym_off = dynstr_off = None
    for s in e.shdrs:
        if s["name"] == ".dynsym":
            dynsym_off, n = s["off"], s["size"] // 24
        if s["name"] == ".dynstr":
            dynstr_off = s["off"]
    out = {}
    for i in range(n):
        st_name, st_info, st_other, st_shndx, st_value, st_size = \
            struct.unpack_from("<IBBHQQ", d, dynsym_off + i * 24)
        nm = e._cstr_at_off(dynstr_off + st_name)
        if nm:
            out[st_value] = nm
    _syms = out
    return out


def label(va):
    s = syms()
    if va in s:
        return s[va]
    keys = sorted(s)
    i = bisect.bisect_right(keys, va) - 1
    if i >= 0:
        return "%s+0x%x" % (s[keys[i]], va - keys[i])
    return "?"


def main(argv):
    e = Elf()
    if argv and argv[0] == "--region":
        lo, hi = int(argv[1], 16), int(argv[2], 16)
        for a in range(lo, hi, 8):
            v = e.ptr_at(a) or 0
            lab = label(v) if v else ""
            print("0x%08x = 0x%016x  %s" % (a, v, lab))
        return 0
    for a in argv:
        va = int(a, 16)
        v = e.ptr_at(va)
        print("0x%08x = 0x%016x  %s" % (va, v or 0, label(v) if v else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
