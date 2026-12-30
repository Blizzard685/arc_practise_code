#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scan_timer2.py —— 按"结构体布局指纹"找所有认识 Timer 的函数。

Timer 布局（由 Timer::update @0xD6FA64 反汇编直接读出，和模块 GameStructs.hpp 一致）：
  +0x10 int32  epoch/base     +0x20 int32 msA   +0x24 int32
  +0x28 int32  msB            +0x2C uint8       +0x2D uint8 flag(is-audio)
  +0x2E uint8                 +0x2F uint8       +0x30 int32  lead-in
  +0x34 int32  msC(delta)     +0x38 int32

判据：同一 FDE 内，**同一个寄存器**在 {0x20,0x24,0x28,0x2c,0x2d,0x2e,0x2f,0x30,0x34,0x38}
里命中 >=3 个不同偏移 ⇒ 该寄存器就是 Timer*（误报率极低）。
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import disasm as D   # noqa

LINE_RE = re.compile(r"^\s*([0-9a-f]{4,9}):\s*(.*)$")
ACC = re.compile(r"^(ldr|ldrb|ldrh|ldrsw|ldur|ldurb|str|strb|stur|sturb)\s+w?\d+,\s*\[x(\d+)(?:, #(0x[0-9a-f]+))?\]$")
WANT = {0x10, 0x20, 0x24, 0x28, 0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x34, 0x38}
CHUNK = 8 << 20


def main():
    fdes = D.fdes()
    fi = 0
    cur = None
    acc = {}           # reg -> {off: (addr, text)}
    hits = {}
    blob = D.data()
    pos = 0
    tail = b""
    total = len(blob)
    n = 0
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
                # 结算
                for reg, offs in acc.items():
                    common = set(offs) & WANT
                    # Timer 指纹：同一寄存器同时被访问 #0x2d(flag) 与 #0x34(msC)
                    if 0x2d in common and 0x34 in common:
                        hits.setdefault(cur if cur is not None else -1, []).append(
                            (reg, sorted(common), dict(offs)))
                cur = fn
                acc = {}
            n += 1
            mm = ACC.match(t)
            if mm:
                off = int(mm.group(3), 16) if mm.group(3) else 0
                acc.setdefault(mm.group(2), {})[off] = (a, t)
    for reg, offs in acc.items():
        common = set(offs) & WANT
        if 0x2d in common and 0x34 in common:
            hits.setdefault(cur if cur is not None else -1, []).append(
                (reg, sorted(common), dict(offs)))
    print("扫描 %d 行；命中函数 %d 个" % (n, len(hits)))
    for fn, lst in sorted(hits.items()):
        ent, end = D.func_of(fn)
        print("\n== 函数 0x%08x .. 0x%08x (%dB)" % (ent or 0, end or 0, (end or 0) - (ent or 0)))
        for reg, offs, allacc in lst:
            print("   x%-3s 命中偏移: %s" % (reg, " ".join(hex(o) for o in offs)))
            for o in offs:
                a, t = allacc[o]
                print("        %8x  %s" % (a, t))
    return 0


if __name__ == "__main__":
    main()
