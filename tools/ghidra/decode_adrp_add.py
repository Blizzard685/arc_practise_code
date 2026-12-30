#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""decode_adrp_add.py —— 把 `adrp xN, P` + `add xN, xN, #I` 的**真实目标地址**算出来。

为什么需要（实测踩过的坑）：
  `llvm-objdump` 对 adrp 打印的 label 是它自己猜的最近符号，**不是**该地址的真实内容归属；
  而 `add` 的立即数在反汇编里是 **#0x638 这种十进制+可能省略高位** 的形态。
  想确认"这段代码到底引用了哪条字符串"，只能按 AArch64 的编码规则自己算：
    adrp  : imm = (immhi:immlo << 12)，基址 = (PC & ~0xFFF) + imm
    add   : 若在 adrp 之后对同一寄存器，则目标 = adrp目标 + imm（非移位形式）

用法:
  python decode_adrp_add.py <反汇编文本片段文件>
  # 片段里每行形如：
  #   c23354: d0ffcac0     	adrp	x0, 0x57d000 <...>
  #   c2335c: 9118e000     	add	x0, x0, #0x638
  输入也可以直接是 `llvm-objdump` 的完整输出，本工具只挑 adrp/add 行处理。
"""
import re
import sys
from pathlib import Path

SO = Path(r"D:\arc-work\re\libcocos2dcpp.so")

ADRP_RE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+adrp\s+(x\d+|w\d+),\s+(\S+)")
ADD_RE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+add\s+(x\d+|w\d+),\s+(x\d+|w\d+),\s+#(\S+)")


def adrp_target(pc, word):
    """按 AArch64 编码算 adrp 的目标地址。"""
    immlo = (word >> 29) & 0x3
    immhi = (word >> 5) & 0x7FFFF
    imm = ((immhi << 2) | immlo) << 12
    if imm & (1 << 32):
        imm -= 1 << 33
    return ((pc & ~0xFFF) + imm) & 0xFFFFFFFFFFFFFFFF


def parse_imm(text):
    text = text.strip().lstrip("#")
    neg = text.startswith("-")
    text = text.lstrip("-")
    value = int(text, 16) if text.lower().startswith("0x") else int(text, 10)
    return -value if neg else value


def main(argv):
    if len(argv) != 1:
        print(__doc__)
        return 1
    lines = Path(argv[0]).read_text(encoding="utf-8", errors="replace").splitlines()

    last = {}   # reg -> (pc, target)
    for line in lines:
        m = ADRP_RE.match(line)
        if m:
            pc = int(m.group(1), 16)
            word = int(m.group(2), 16)
            reg = m.group(3)
            target = adrp_target(pc, word)
            last[reg] = (pc, target)
            continue
        m = ADD_RE.match(line)
        if m:
            pc = int(m.group(1), 16)
            reg = m.group(3)
            src = m.group(4)
            imm = parse_imm(m.group(5))
            if src in last and last[src][0] < pc:
                final = (last[src][1] + imm) & 0xFFFFFFFFFFFFFFFF
                data = SO.read_bytes() if SO.exists() else b""
                text = ""
                if data and final < len(data):
                    chunk = data[final:final + 72]
                    text = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
                print("0x%08x: %s = 0x%08x  ->  %r" % (pc, reg, final, text))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
