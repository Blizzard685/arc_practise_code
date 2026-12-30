#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scan_flag.py —— 只对"写了 [x?, #0x2d] 的候选函数"做深查（不扫全库，快）。

对每个 strb wN,[xR,#0x2d] 候选点，取出所在函数，再看同一寄存器 R 在该函数里
还访问了哪些 Timer 特征偏移。命中 >=2 个其它特征偏移 ⇒ 这个 #0x2d 很可能就是
Timer::flag（is-audio-timer）。
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import disasm as D   # noqa

LINE_RE = re.compile(r"^\s*([0-9a-f]{4,9}):\s*(.*)$")
STRB2D = re.compile(r"^strb\s+w\d+,\s*\[x(\d+), #0x2d\]$")
ACC = re.compile(r"^(ldr|ldrb|ldrh|ldrsw|ldur|ldurb|str|strb|stur|sturb)\s+w?\d+,\s*\[x(\d+)(?:, #(0x[0-9a-f]+))?\]$")
FEAT = {0x10, 0x20, 0x24, 0x28, 0x2c, 0x2e, 0x2f, 0x30, 0x34, 0x38}


def main():
    text = D.data().decode("utf-16-le", "replace")
    cands = []
    for line in text.splitlines():
        m = LINE_RE.match(line)
        if not m:
            continue
        t = m.group(2).rstrip()
        ms = STRB2D.match(t)
        if ms:
            cands.append((int(m.group(1), 16), ms.group(1), t))
    print("strb->#0x2d 候选点 %d 个" % len(cands))
    seen = set()
    for a, reg, t in cands:
        lo, hi = D.func_of(a)
        if (lo, reg) in seen:
            continue
        seen.add((lo, reg))
        feats = []
        for aa, tt in D.iter_func(a):
            mm = ACC.match(tt)
            if mm and mm.group(2) == reg and mm.group(3):
                off = int(mm.group(3), 16)
                if off in FEAT:
                    feats.append((aa, off, tt))
        if len(feats) >= 2:
            print("\n== 候选 strb @0x%08x (x%s)  函数 0x%08x..0x%08x" % (a, reg, lo, hi))
            for aa, off, tt in feats:
                print("     %8x  %s" % (aa, tt))
    return 0


if __name__ == "__main__":
    main()
