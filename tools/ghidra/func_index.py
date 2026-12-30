#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""func_index.py —— 用 .eh_frame 的 FDE 表建立**客观**函数边界索引。

为什么不用"按序言猜边界"：
  本库（strip 过的 libcocos2dcpp.so）实测存在**两种序言形态**：
    形态 A:  stp x29, x30, [sp, #-N]!   （之后没有 sub sp）
    形态 B:  sub sp, sp, #N  /  stp x29, x30, [sp, #N]
  所以"真入口应当紧跟着 sub sp, sp, #imm"这条判据在本库**不成立**
  （反例：已知真入口 0x1215ac4、0x7771ec、0xcce050 后面都不是 sub sp）。
  可靠的边界来源是 .eh_frame 的 FDE 表（链接器/编译器产出，不是我猜的）。

用法：
  # 1) 生成 FDE 列表（一次即可）
  tools/ghidra/ehframe.txt            ← llvm-dwarfdump --debug-frame 过滤 FDE 行
  # 2) 查询
  python func_index.py <地址> [<地址> ...]      # 查某地址落在哪个函数、函数多大、序言形态
  python func_index.py --contains 0x1057fb0     # 同上
  python func_index.py --list 0x1057000 0x1059000   # 列出区间内所有函数入口
  python func_index.py --gaps                   # 统计 FDE 覆盖情况（找洞）
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FDE_FILE = ROOT / "tools" / "re-notes" / "ehframe.txt"

FDE_RE = re.compile(r"pc=([0-9a-f]{8,16})\.\.\.([0-9a-f]{8,16})")


def load_fdes(path=FDE_FILE):
    """返回 [(start, end, kind)]，kind: 'range' 正常 / 'single' 末尾单地址(无长度标记)。"""
    out = []
    text = Path(path).read_text(encoding="ascii", errors="replace")
    for line in text.splitlines():
        m = FDE_RE.search(line)
        if not m:
            continue
        a, b = int(m.group(1), 16), int(m.group(2), 16)
        out.append((a, b))
    out.sort()
    return out


def build(fdes):
    """FDE 一律**不合并** —— 本库有 .gcc_except_table（异常表），
    同一个函数会被拆成多个不连续 FDE；合并会造出几百万字节的假函数。
    每条 FDE 当作一个候选区间，查询时取"起点 <= addr 且覆盖 addr"的最靠后一条。"""
    return [[a, b] for a, b in fdes]


def nearest_entry(funcs, addr):
    """返回 (覆盖 addr 的 FDE, 它的起点之前最近的一个 FDE 起点)。
    用来区分"addr 是某条 FDE 的起点"与"addr 落在函数中间"。"""
    cover = None
    for s, e in funcs:
        if s <= addr < e:
            cover = (s, e)
    prev = None
    for s, e in funcs:
        if s <= addr:
            prev = (s, e)
        else:
            break
    return cover, prev


def find(funcs, addr):
    """二分查找包含 addr 的函数区间（含 end 边界）。"""
    lo, hi = 0, len(funcs) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        s, e = funcs[mid]
        if addr < s:
            hi = mid - 1
        elif addr >= e:
            lo = mid + 1
        else:
            return mid, funcs[mid]
    return None, None


def main(argv):
    funcs = build(load_fdes())
    if not argv:
        print(__doc__)
        return 0

    if argv[0] == "--gaps":
        span = funcs[-1][1] - funcs[0][0]
        covered = sum(e - s for s, e in funcs)
        print("FDE 条数(未合并): %d" % len(funcs))
        print("区间跨度: 0x%x .. 0x%x" % (funcs[0][0], funcs[-1][1]))
        print("覆盖字节: %d / 跨度 %d (%.1f%%)" % (covered, span, 100.0 * covered / span))
        gaps = []
        for i in range(1, len(funcs)):
            if funcs[i][0] > funcs[i - 1][1]:
                gaps.append((funcs[i - 1][1], funcs[i][0]))
        gaps.sort(key=lambda g: g[0] - g[1])
        print("洞数: %d；最大 5 个洞:" % len(gaps))
        for a, b in gaps[:5]:
            print("  0x%08x .. 0x%08x  (%d 字节)" % (a, b, b - a))
        return 0

    if argv[0] == "--around":
        addr = int(argv[1], 16)
        n = int(argv[2]) if len(argv) > 2 else 4
        covers = [(s, e) for s, e in funcs if s <= addr < e]
        print("0x%08x 落在 %d 条 FDE 内:" % (addr, len(covers)))
        for s, e in covers:
            print("   FDE 0x%08x .. 0x%08x  (%d 字节)" % (s, e, e - s))
        before = [(s, e) for s, e in funcs if e <= addr][-n:]
        print("它之前最近的 %d 条 FDE 尾部:" % len(before))
        for s, e in before:
            print("   0x%08x .. 0x%08x  (%d 字节)" % (s, e, e - s))
        return 0

    if argv[0] == "--list":
        lo = int(argv[1], 16)
        hi = int(argv[2], 16)
        for s, e in funcs:
            if lo <= s < hi:
                print("0x%08x .. 0x%08x  (%d 字节)" % (s, e, e - s))
        return 0

    for a in argv:
        if a == "--contains":
            continue
        addr = int(a, 16)
        idx, rng = find(funcs, addr)
        if not rng:
            print("0x%08x  ** 不在任何 FDE 覆盖范围内 **" % addr)
            continue
        s, e = rng
        print("0x%08x  函数 0x%08x .. 0x%08x  (%d 字节)  入口偏移 +0x%x"
              % (addr, s, e, e - s, addr - s))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
