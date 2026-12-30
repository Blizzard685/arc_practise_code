#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""vtdump.py —— 打印某 vtable 每个槽的入口 + 前 N 条指令（用来快速识别 update/虚函数身份）。

用法:
  python tools/ghidra/vtdump.py 0x1ad5c08 --n 14            # vtable 基址(offset-to-top)
  python tools/ghidra/vtdump.py 0x1ad5c08 --n 14 --from 1 --to 80
"""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from elfutil import Elf   # noqa
import disasm as D        # noqa


def main(argv):
    e = Elf()
    base = int(argv[0], 16)
    n = int(argv[argv.index("--n") + 1]) if "--n" in argv else 12
    lo = int(argv[argv.index("--from") + 1]) if "--from" in argv else 0
    hi = int(argv[argv.index("--to") + 1]) if "--to" in argv else 80
    print("vtable base 0x%08x, typeinfo=0x%x, offset-to-top=0x%x"
          % (base, e.ptr_at(base + 8) or 0, e.ptr_at(base) or 0))
    for i in range(lo, hi):
        f = e.ptr_at(base + 16 + 8 * i)
        if not f:
            print("[%2d] (空)" % i)
            continue
        ent, end = D.func_of(f)
        if ent is None:
            print("[%2d] 0x%08x  <非 FDE 覆盖>" % (i, f))
            continue
        ins = list(D.iter_func(f))
        print("[%2d] vfn@0x%08x = 0x%08x  FDE 0x%08x..0x%08x (%dB) 前 %d 条:"
              % (i, base + 16 + 8 * i, f, ent, end, end - ent, n))
        for a, t in ins[:n]:
            print("        %8x: %s" % (a, t))
        if len(ins) > n:
            print("        ... (共 %d 行)" % len(ins))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
