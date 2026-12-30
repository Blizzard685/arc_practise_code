# -*- coding: utf-8 -*-
"""解码 AssetVirtualizer 的"记录转储"十六进制串，输出字段偏移与内容。

用途（B1）：引擎的曲目记录里到底有哪些字段、哪个字段决定"归哪个包 / 显不显示"。
模块的 `DumpRuntimeRecord` 会把记录原始字节打成长 hex，本脚本把它还原成
"偏移 → 值 / ASCII" 的清单，并按小端解出指针与整数，避免手数字节。

用法：
  python tools/decode_record_dump.py --hex "2a61685f7a65..." 
  python tools/decode_record_dump.py --log-file <本地保存的日志行文件>
"""
from __future__ import annotations

import argparse
import struct
import sys


def render(data: bytes) -> None:
    print("总长度 = %d 字节（0x%x）" % (len(data), len(data)))
    print()
    print("%-6s %-34s %s" % ("偏移", "十六进制", "解读"))
    print("-" * 96)
    for off in range(0, len(data), 16):
        chunk = data[off:off + 16]
        hexs = " ".join("%02x" % b for b in chunk)
        notes = []
        # 可打印 ASCII（长度 >= 4 才值得标）
        run = ""
        for b in chunk:
            if 0x20 <= b < 0x7F:
                run += chr(b)
            else:
                if len(run) >= 4:
                    notes.append("ASCII %r" % run)
                run = ""
        if len(run) >= 4:
            notes.append("ASCII %r" % run)
        # 小端整数（仅当看起来像小数值时）
        if len(chunk) >= 8:
            v = struct.unpack_from("<Q", chunk, 0)[0]
            if 0 < v < (1 << 32) and not notes:
                notes.append("u64=%d" % v)
        print("%-6s %-34s %s" % ("0x%02x" % off, hexs, "; ".join(notes)))
    print()
    # 首字段通常是 std::string（SSO）
    if len(data) > 24:
        first = data[0]
        if first & 1 == 0:
            n = first >> 1
            print("首字段像 SSO std::string：长度=%d 内容=%r" % (n, data[1:1 + n].decode("utf-8", "replace")))
        else:
            print("首字段像长 std::string（堆指针形态，首字节奇数=0x%02x）" % first)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--hex", default="")
    ap.add_argument("--file", default="")
    args = ap.parse_args()

    text = args.hex
    if args.file:
        with open(args.file, encoding="utf-8", errors="replace") as f:
            text = f.read()
    # 从文本里抓最长的连续十六进制串
    best = ""
    cur = ""
    for ch in text:
        if ch in "0123456789abcdefABCDEF":
            cur += ch
        else:
            if len(cur) > len(best):
                best = cur
            cur = ""
    if len(cur) > len(best):
        best = cur
    if len(best) < 32:
        print("没找到十六进制串")
        return 1
    if len(best) % 2:
        best = best[:-1]
    render(bytes.fromhex(best))
    return 0


if __name__ == "__main__":
    sys.exit(main())
