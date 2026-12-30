# -*- coding: utf-8 -*-
"""在 .so 里给定地址，用**原始反汇编**找出它所属函数的边界并整段反汇编。

为什么不靠 Ghidra 的函数边界（实测踩坑）：
  `functions.csv` 里 `_INIT_390` 声明大小 1280 字节，但我用机器码扫出来的三处
  "读曲库资产"引用分别在 +0x4b8 / +0x504 / +0x550 —— 后两处**落在声明范围之外**。
  把 0x928668 交给 Ghidra 反编译，得到的函数体里**根本没有那三条字符串**。
  ⇒ 这个 strip 过的静态库上，Ghidra 的函数边界/名字都不能直接当依据。

做法：
  · AArch64 函数序言常见形态是 `sub sp, sp, #N`（0xD10xxxxx 一带）或
    `stp x29, x30, [sp, #-N]!`（0xA9Bxxxxx 一带）；
  · 从目标地址**往前**找最近的序言、**往后**找最近的 `ret`（0xD65F03C0），
    得到 [start, end)，再用 llvm-objdump 整段反汇编。

用法：
  python tools/ghidra/find_function.py --so <so> --addr 0x928668
"""
from __future__ import annotations

import argparse
import struct
import subprocess
import sys

OBJDUMP = r"D:\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-objdump.exe"

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402


def is_prologue(w: int) -> bool:
    # stp x29, x30, [sp, #-N]!   （帧指针建立）
    if (w & 0xFFC003FF) == 0xA98003FD or (w & 0xFFC003FF) == 0xA90003FD:
        return True
    # stp x29, x30, [sp, #imm]  （有些编译器先 sub 再 stp，此处兜底）
    if (w & 0xFFE003FF) == 0xA90003FD:
        return True
    return False


def is_ret(w: int) -> bool:
    return w == 0xD65F03C0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--so", required=True)
    ap.add_argument("--addr", required=True, help="目标虚拟地址，如 0x928668")
    ap.add_argument("--back", type=int, default=0x4000, help="往前找序言的最大距离")
    ap.add_argument("--fwd", type=int, default=0x4000, help="往后找 ret 的最大距离")
    ap.add_argument("--show", type=int, default=0, help="只显示前 N 行反汇编（0=全部）")
    args = ap.parse_args()

    blob, segs = read_elf(args.so)
    va = int(args.addr, 16)

    seg = None
    for s in segs:
        if s.flags & 1 and s.vaddr <= va < s.vaddr + s.filesz:
            seg = s
            break
    if seg is None:
        print("地址不在可执行段里")
        return 1

    def word(vaddr: int):
        off = seg.vaddr_to_off(vaddr)
        if off is None or off + 4 > len(blob):
            return None
        return struct.unpack_from("<I", blob, off)[0]

    start = None
    v = va
    while v > va - args.back and v >= seg.vaddr:
        w = word(v)
        if w is None:
            break
        if is_prologue(w):
            start = v
            break
        v -= 4
    if start is None:
        start = va
        print("（往前没找到标准序言，从目标地址开始反汇编）")

    end = None
    v = va
    while v < va + args.fwd and v < seg.vaddr + seg.filesz:
        w = word(v)
        if w is None:
            break
        if is_ret(w):
            end = v + 4
            break
        v += 4
    if end is None:
        end = va + 0x400
        print("（往后没找到 ret，截断到 +0x400）")

    print("函数边界推定：0x%08x .. 0x%08x（大小 %d 字节，目标在 +0x%x）"
          % (start, end, end - start, va - start))
    print()
    cmd = [OBJDUMP, "-d", "--start-address=0x%x" % start, "--stop-address=0x%x" % end, args.so]
    out = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    lines = [l for l in (out.stdout or "").splitlines() if l.strip()]
    body = lines[5:] if len(lines) > 5 else lines
    if args.show:
        body = body[: args.show]
    for l in body:
        print(l)
    return 0


if __name__ == "__main__":
    sys.exit(main())
