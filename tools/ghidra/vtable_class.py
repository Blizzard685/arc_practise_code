"""从 vtable 地址反查它属于哪个类（合并 .rela.dyn 的 R_AARCH64_RELATIVE）。

本库的 `.data.rel.ro`（含所有 vtable）在文件里**全是 0**，槽位由加载时的重定位填充，
所以直接 hexdump 拿不到任何东西 —— 必须解析 `.rela.dyn` 把 addend 填回去。

Itanium C++ ABI 的 vtable 布局：
    [0] offset-to-top
    [1] typeinfo 指针（**就是 typeinfo 对象的地址**）
    [2..] 虚函数槽
typeinfo 对象 = { vptr, __type_name(const char*), __base_type... }
所以 `vtable[1]` 直接给出 typeinfo 对象地址，再读它的 `+0x08` 就是类名字符串指针。

⚠️ **2026-10-06 修正（此前有 off-by-0x10 bug）**：本文件曾写成
`ti = qword(va+8) - 0x10`，理由是"vtable[1] 指向 typeinfo+0x10"。**这是错的** ——
用已知基准实测：`ScrollViewBar` 的 vtable 符号 `0x1AFAE08`，其 `[+0x08] = 0x1AEDD78`，
而 `0x1AEDD78 + 0x08` 读出的名字串正是 `"N7cocos2d2ui13ScrollViewBarE"`；
再减 `0x10` 得到空名字。⇒ **`ti = qword(va+8)`，不要再减。**

用法:
    python tools/ghidra/vtable_class.py 0x1AFAE08 [0x1AC2640 ...]
    注意：参数应是 **vtable 符号地址（= 对象里的 vptr − 0x10）**，不是 vptr 本身。
    传 vptr 也能跑但会读出垃圾（[+0x00] 会是一个函数地址而不是 0）。
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description="vtable -> class name (relocation aware)")
    p.add_argument("vtable_vas", nargs="+",
                   help="vtable 符号地址（VA，十六进制，带 0x）。"
                        "⚠️ 是 vtable 符号 = 对象里的 vptr − 0x10，不是 vptr 本身")
    p.add_argument("--so", default=r"D:\arc-work\re\libcocos2dcpp.so")
    return p.parse_args()


def read_relocations(data: bytes, vaddr_of_offset: int) -> dict[int, int]:
    """返回 {r_offset: addend}（只收 R_AARCH64_RELATIVE = 1027 / 0x403）。"""
    # 用 llvm-readelf 太慢，这里手动瘦身：找 .rela.dyn 段由 ELF 段表给出。
    raise NotImplementedError


def main() -> int:
    args = parse_args()
    so = Path(args.so)
    if not so.is_file():
        print(f"找不到 {so}", file=sys.stderr)
        return 2
    data = so.read_bytes()

    # --- 解析 ELF 段表，拿 .rela.dyn 的文件偏移/大小/VA ---
    (e_shoff,) = struct.unpack_from("<Q", data, 0x28)
    (e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHH", data, 0x3A)
    shstr_off = None
    sections = []
    for i in range(e_shnum):
        base = e_shoff + i * e_shentsize
        name, stype, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
            "<IIQQQQIIQQ", data, base)
        sections.append(dict(name=name, type=stype, addr=addr, off=off, size=size,
                             link=link, entsize=entsize))
        if i == e_shstrndx:
            shstr_off = off

    def sec_name(idx: int) -> str:
        if shstr_off is None:
            return ""
        end = data.index(b"\0", shstr_off + sections[idx]["name"])
        return data[shstr_off + sections[idx]["name"]:end].decode("ascii", "replace")

    rela = None
    for i in range(e_shnum):
        if sec_name(i) == ".rela.dyn":
            rela = sections[i]
            break
    if rela is None:
        print("没找到 .rela.dyn", file=sys.stderr)
        return 2

    # --- 收集 R_AARCH64_RELATIVE：type=1027(0x403)；也收 ABS64(257) 作参考 ---
    relocs: dict[int, int] = {}
    off, size = rela["off"], rela["size"]
    for k in range(0, size, 24):
        r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off + k)
        r_type = r_info & 0xFFFFFFFF
        if r_type in (1027, 1025, 1026, 257):
            relocs[r_offset] = r_addend

    print(f".rela.dyn: {size // 24} 条，收录 {len(relocs)} 条（RELATIVE/ABS64）")

    def qword(va: int) -> int:
        """读 VA 处的 8 字节：优先用重定位的 addend，否则读文件。"""
        if va in relocs:
            return relocs[va]
        if 0 <= va < len(data) - 8:
            return struct.unpack_from("<Q", data, va)[0]
        return 0

    def cstr(va: int) -> str:
        if not (0 <= va < len(data)):
            return "?"
        end = data.find(b"\0", va)
        return data[va:end].decode("ascii", "replace") if end > 0 else "?"

    for raw in args.vtable_vas:
        va = int(raw, 16)
        offset_to_top = qword(va)
        ti = qword(va + 8)               # ★ 直接就是 typeinfo 对象地址（不要再 -0x10）
        name_slot = ti + 8               # __type_name 字段地址
        name_va = qword(name_slot)       # 指向 cstr
        # typeinfo 自己的 vptr（用于确认这是个 typeinfo）
        ti_vptr = qword(ti)
        name = cstr(name_va)
        # 第 3 个虚函数槽（跳过 offset-to-top 与 typeinfo）
        first_code = qword(va + 16)
        print(f"\nvtable @ 0x{va:X}")
        print(f"  offset-to-top = {offset_to_top}")
        print(f"  typeinfo      = 0x{ti:X}（其 vptr = 0x{ti_vptr:X}）")
        print(f"  类名          = {name!r}")
        print(f"  首个虚函数槽   = 0x{first_code:X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
