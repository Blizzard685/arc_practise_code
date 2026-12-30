# -*- coding: utf-8 -*-
"""在 ELF 里按**内容**搜字符串，输出真实的虚拟地址。

为什么不能信 Ghidra 的 `s_<内容>_<hex>` 标签（实测踩坑，很重要）：
  标签名里的那个 hex 是 **Label 自己所在的地址**（Ghidra 把字符串标成
  `s_<内容>_<地址>`，但地址未必等于字符串数据的起始地址；我们实测拿它去读内存，
  读出来是乱码/别的数据）⇒ 用它做 xref 会得到**完全错误**的函数（把
  `std::__time_get_storage` 报成了曲库加载函数）。

做法：解析 ELF program header 建立 文件偏移 ↔ 虚拟地址 映射，然后在数据段里
**按字节搜**目标字符串，命中即为真实地址（并可直接拿去 find_addr_refs.py 扫引用）。

用法：
  python tools/ghidra/find_string_va.py --elf <so> --text "songs/songlist" --text "songs/packlist"
"""
from __future__ import annotations

import argparse
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools\ghidra")
from find_addr_refs import read_elf  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--text", action="append", required=True, help="要搜的字符串（可重复）")
    ap.add_argument("--limit", type=int, default=10, help="每个字符串最多报几处")
    args = ap.parse_args()

    blob, segs = read_elf(args.elf)
    print("ELF = %s（%d 字节，%d 个 PT_LOAD）" % (args.elf, len(blob), len(segs)))
    print()

    addrs_out = []
    for text in args.text:
        needle = text.encode("ascii")
        found = []
        for seg in segs:
            data = blob[seg.off:seg.off + seg.filesz]
            start = 0
            while True:
                idx = data.find(needle, start)
                if idx < 0:
                    break
                # 只认"以 NUL 结尾"的完整 C 字符串（避免命中的是别处的长串中间一段）
                after = idx + len(needle)
                nul = after < len(data) and data[after] == 0
                found.append((seg.vaddr + idx, nul))
                start = idx + 1
                if len(found) >= args.limit:
                    break
            if len(found) >= args.limit:
                break
        print("%-24s 命中 %d 处" % (text, len(found)))
        for va, nul in found:
            print("    0x%08x  %s" % (va, "NUL 结尾（真的是独立字符串）" if nul else "后接其他字符（可能是长串的一部分）"))
            if nul:
                addrs_out.append(va)
        print()
    if addrs_out:
        print("建议拿去扫引用（find_addr_refs.py）的地址：")
        print("  " + " ".join("--addr 0x%x" % a for a in addrs_out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
