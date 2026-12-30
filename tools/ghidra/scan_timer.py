#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scan_timer.py —— 单遍扫描反汇编，找"谁写了 Timer 的字段"。

Timer 布局（模块 src/game/GameStructs.hpp 已 static_assert 钉死）：
  +0x20 int32 msA   (音频毫秒)      +0x28 int32 msB (起始偏移)
  +0x2D uint8 flag  (is-audio-timer) +0x34 int32 msC (非音频毫秒)
Gameplay+0x30 = Timer*

判据：同一 FDE 内出现 `ldr xA,[xB,#0x30]`（拿到 Timer*）之后，
      又出现 `str/stur/strb [xA, #0x20|0x28|0x34|0x2d]`。

分块按二进制读（文件是 UTF-16LE），不把 400MB 一次性读进内存。
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import disasm as D   # noqa

LINE_RE = re.compile(r"^\s*([0-9a-f]{4,9}):\s*(.*)$")
LD30 = re.compile(r"^ldr\s+x(\d+),\s*\[x\d+, #0x30\]$")
ST = re.compile(r"^(str|stur|strb|sturb)\s+w\d+,\s*\[x(\d+), #(0x20|0x28|0x34|0x2d)\]$")
CHUNK = 8 << 20


def main():
    fdes = D.fdes()
    fi = 0
    cur = None
    pend = {}
    hits = {}
    n = 0
    blob = D.data()
    pos = 0
    tail = b""
    total = len(blob)
    while pos < total:
        chunk = tail + blob[pos:pos + CHUNK]
        pos += CHUNK
        lines = chunk.split(b"\n\x00")
        tail = lines.pop()
        for lb in lines:
            if lb.endswith(b"\r\x00"):
                lb = lb[:-2]
            try:
                line = lb.decode("utf-16-le")
            except Exception:
                continue
            m = LINE_RE.match(line)
            if not m:
                continue
            a = int(m.group(1), 16)
            t = m.group(2).rstrip()
            while fi < len(fdes) and fdes[fi][1] <= a:
                fi += 1
            fn = fdes[fi][0] if fi < len(fdes) and fdes[fi][0] <= a < fdes[fi][1] else None
            if fn != cur:
                cur = fn
                pend = {}
            n += 1
            mm = LD30.match(t)
            if mm:
                pend[mm.group(1)] = a
                continue
            ms = ST.match(t)
            if ms and ms.group(2) in pend:
                hits.setdefault(fn, []).append((a, t, pend[ms.group(2)]))
    print("扫描 %d 行" % n)
    print("命中函数 %d 个：" % len(hits))
    for fn, lst in sorted(hits.items()):
        ent, end = D.func_of(fn)
        print("\n== 函数 0x%08x .. 0x%08x (%dB)" % (ent or 0, end or 0, (end or 0) - (ent or 0)))
        for a, t, src in lst:
            print("   %8x: %-42s  (Timer* 取自 %x)" % (a, t, src))


if __name__ == "__main__":
    main()
