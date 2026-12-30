#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""showfunc.py —— 用 FDE 表定边界，打印某地址所在函数的反汇编（读 UTF-16 缓存）。

用法:
  python tools/ghidra/showfunc.py 0xa41070
  python tools/ghidra/showfunc.py 0xa41070 --len 40
  python tools/ghidra/showfunc.py 0xa41070 --needle fadd     # 只看含 fadd 的行 +-2 行
  python tools/ghidra/showfunc.py 0xa41070 --grep "fadd|str"  # 正则
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import disasm as D  # noqa


def main(argv):
    if not argv:
        print(__doc__)
        return 0
    addr = int(argv[0], 16)
    lo, hi = D.func_of(addr)
    print("== FDE 0x%08x .. 0x%08x (%d bytes)  查询点 +0x%x"
          % (lo, hi, hi - lo, addr - lo))
    lines = list(D.iter_func(addr))
    print("== 反汇编 %d 行" % len(lines))
    nlen = int(argv[argv.index("--len") + 1]) if "--len" in argv else None
    needle = argv[argv.index("--needle") + 1] if "--needle" in argv else None
    grepp = argv[argv.index("--grep") + 1] if "--grep" in argv else None
    if needle or grepp:
        rx = re.compile(grepp) if grepp else None
        hits = [k for k, (a, t) in enumerate(lines)
                if (needle and needle in t) or (rx and rx.search(t))]
        for k in hits:
            for j in range(max(0, k - 3), min(len(lines), k + 4)):
                mark = ">>" if j == k else "  "
                a, t = lines[j]
                print("%s %8x:  %s" % (mark, a, t))
            print("   ---")
        return 0
    if nlen:
        lines = lines[:nlen]
    for a, t in lines:
        print("  %8x:  %s" % (a, t))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
