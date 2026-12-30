#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""rtti.py —— 从 .rodata 里的类型名串（形如 "12GameTimeline"，本库不带 _ZTS 前缀）
解析出 typeinfo → vtable → 虚函数表，并打印每个虚函数的 FDE 入口。

用法:
  python tools/ghidra/rtti.py GameTimeline GameScene LogicChart
  python tools/ghidra/rtti.py --nameva 0x505d2c
"""
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from elfutil import Elf   # noqa

ROOT = HERE.parents[1]
FDE_FILE = ROOT / "tools" / "re-notes" / "ehframe.txt"
FDE_RE = re.compile(r"pc=([0-9a-f]{8,16})\.\.\.([0-9a-f]{8,16})")
_fdes = None


def fdes():
    global _fdes
    if _fdes is None:
        _fdes = []
        for line in FDE_FILE.read_text(errors="replace").splitlines():
            m = FDE_RE.search(line)
            if m:
                _fdes.append((int(m.group(1), 16), int(m.group(2), 16)))
        _fdes.sort()
    return _fdes


def func_entry(addr):
    for s, e in fdes():
        if s <= addr < e:
            return s, e
        if s > addr:
            break
    return None, None


def find_name_strings(e, cls):
    """找形如 <len><name> 的类型名串（本库不带 _ZTS）。"""
    pat = ("%d%s" % (len(cls), cls)).encode()
    out = []
    for m in re.finditer(re.escape(pat), e.data):
        va = e.off2va(m.start())
        if va is None:
            continue
        # 前后必须是 NUL（独立串）
        if e.data[m.start() - 1:m.start()] != b"\x00":
            continue
        if e.data[m.start() + len(pat):m.start() + len(pat) + 1] != b"\x00":
            continue
        out.append(va)
    return out


def dump_vtable(e, ti_va, label):
    print("  typeinfo @ 0x%08x  (its own vptr=0x%x)" % (ti_va, e.ptr_at(ti_va) or 0))
    slots = e.findptr(ti_va, 32)
    if not slots:
        print("    (没有 vtable 引用这个 typeinfo)")
    for vl, src in slots:
        sec = e.sec_of(vl)
        if sec and sec["name"] not in (".data.rel.ro", ".data"):
            continue
        top = e.ptr_at(vl - 8)
        print("    vtable @ 0x%08x [%s]  offset-to-top=0x%x" % (vl, src, top or 0))
        i = 0
        while i < 64:
            f = e.ptr_at(vl + 8 * i)
            if f is None:
                break
            ent, end = func_entry(f)
            mark = ""
            if ent is None:
                mark = "  <不在任何 FDE 内 -- 可能不是代码指针>"
                print("      [%2d] @0x%08x = 0x%08x%s" % (i, vl + 8 * i, f, mark))
                i += 1
                if i > 3 and f == 0:
                    break
                continue
            delta = "" if ent == f else "  (落点: 函数 0x%08x +0x%x)" % (ent, f - ent)
            sz = end - ent
            print("      [%2d] @0x%08x = 0x%08x  (FDE 0x%08x..0x%08x, %d B)%s"
                  % (i, vl + 8 * i, f, ent, end, sz, delta))
            i += 1


def main(argv):
    e = Elf()
    names = []
    if argv and argv[0] == "--nameva":
        names = [("", int(argv[1], 16))]
    else:
        for cls in argv:
            vs = find_name_strings(e, cls)
            if not vs:
                print("== %s: 未找到类型名串" % cls)
                continue
            for v in vs:
                names.append((cls, v))
    for cls, nva in names:
        print("== %s  名字串 @0x%08x = %r" % (cls or "?", nva, e.cstr(nva)))
        for loc, src in e.findptr(nva, 8):
            sec = e.sec_of(loc)
            print("   name 被 0x%08x [%s] sec=%s 引用" % (loc, src, sec["name"] if sec else "?"))
            if sec and sec["name"] in (".data.rel.ro", ".data"):
                dump_vtable(e, loc - 8, cls)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
