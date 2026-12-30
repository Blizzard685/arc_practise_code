#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""find_sig.py —— 直接在 .so 里搜一段字节签名，报告命中次数与虚拟地址。

用途（C4：两条独立证据）：模块 `ResolveAddress` 只接受**唯一**命中，
所以入库 profile 的 `kSig*` 必须先证明在本 .so 里唯一。本工具用文件偏移 ↔
虚拟地址映射（读 ELF program header）把命中位置换算成 VA，便于和 objdump 对照。

用法:
  python find_sig.py FFD10643FF...          # 十六进制字节串（可带空格）
  python find_sig.py --from-profile 0x1057fac 16   # 从真实入口读前 N 字节当签名校验
"""
import struct
import sys
from pathlib import Path

DEFAULT_SO = Path(r"D:\arc-work\re\libcocos2dcpp.so")


def load_segments(path):
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF":
        raise SystemExit("不是 ELF: %s" % path)
    e_phoff = struct.unpack_from("<Q", data, 0x20)[0]
    e_phentsize = struct.unpack_from("<H", data, 0x36)[0]
    e_phnum = struct.unpack_from("<H", data, 0x38)[0]
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", data, off)[0]
        if p_type != 1:  # PT_LOAD
            continue
        p_offset = struct.unpack_from("<Q", data, off + 0x08)[0]
        p_vaddr = struct.unpack_from("<Q", data, off + 0x10)[0]
        p_filesz = struct.unpack_from("<Q", data, off + 0x20)[0]
        segs.append((p_offset, p_vaddr, p_filesz))
    return data, segs


def va_of_offset(segs, offset):
    for p_offset, p_vaddr, p_filesz in segs:
        if p_offset <= offset < p_offset + p_filesz:
            return p_vaddr + (offset - p_offset)
    return None


def find_all(data, needle, limit=50):
    hits = []
    start = 0
    while True:
        idx = data.find(needle, start)
        if idx < 0:
            break
        hits.append(idx)
        start = idx + 1
        if len(hits) >= limit:
            break
    return hits


def main(argv):
    so = DEFAULT_SO
    if not so.exists():
        raise SystemExit("找不到 %s（引擎 .so 路径可能变了，见交接文档 §1）" % so)
    data, segs = load_segments(so)

    if not argv:
        print(__doc__)
        return 1

    if argv[0] == "--from-profile":
        addr = int(argv[1], 16)
        size = int(argv[2]) if len(argv) > 2 else 16
        # VA -> 文件偏移
        offset = None
        for p_offset, p_vaddr, p_filesz in segs:
            if p_vaddr <= addr < p_vaddr + p_filesz:
                offset = p_offset + (addr - p_vaddr)
        if offset is None:
            raise SystemExit("0x%x 不在任何 PT_LOAD 段内" % addr)
        raw = data[offset:offset + size]
        print("0x%08x 处 %d 字节: %s" % (addr, size, " ".join("%02X" % b for b in raw)))
        print("C++ 字面量: " + " ".join("0x%02X," % b for b in raw))
        needle = raw
    else:
        text = " ".join(argv).replace(",", " ")
        needle = bytes(int(t, 16) for t in text.split())

    hits = find_all(data, needle)
    print("签名 %d 字节，命中 %d 处:" % (len(needle), len(hits)))
    for idx in hits:
        va = va_of_offset(segs, idx)
        print("  文件偏移 0x%08x  ->  VA %s" % (idx, ("0x%08X" % va) if va else "<非映射>"))
    return 0 if len(hits) == 1 else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
