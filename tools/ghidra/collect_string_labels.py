# -*- coding: utf-8 -*-
"""把 Ghidra 导出的 symbols.csv 里"字符串标签"整理成地址清单，供 ExportXrefs.py 定点查询。

为什么要这一步（C4，实测依据）：
  `ExportReBatch.py` 里的 `strings_xrefs.csv` 走的是 `listing.getDefinedData()`，
  而这个 strip 过的 .so 上那个接口**什么都没返回**（实测该文件只有表头）。
  但字符串**在 symbols.csv 里是有的**，形态是 Ghidra 自动打的标签：
      s_songs/songlist_00635615      → 地址 00635615，内容 "songs/songlist"
      s_[PACKLIST]_0063544d
      s_ct/PackListSidebar.csb_0065fbe6
  即 `s_<内容>_<8位十六进制地址>`。⇒ 直接从标签里还原"内容 + 地址"。

用法：
  python tools/ghidra/collect_string_labels.py --symbols E:\\arc-work\\re\\out\\symbols.csv \\
      --pattern "songlist|packlist|PackList|SongList|songselect" [--out 文件]
  # 不带 --pattern 则列出全部字符串标签（可能很多）
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

# 标签形态：s_<内容>_<hex 地址>。内容里可能出现 '_'，所以地址取**最后**一段
LABEL_RE = re.compile(r"^s_(?P<text>.*)_(?P<addr>[0-9a-fA-F]{6,8})$")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbols", default=r"E:\arc-work\re\out\symbols.csv")
    ap.add_argument("--pattern", default="", help="按正则过滤字符串内容（不区分大小写）")
    ap.add_argument("--limit", type=int, default=0, help="最多输出多少条（0=不限）")
    ap.add_argument("--out", default="", help="把结果写成文件（每行一个地址，供 ExportXrefs.py 用）")
    args = ap.parse_args()

    path = pathlib.Path(args.symbols)
    if not path.is_file():
        print("找不到 %s" % path)
        return 1

    rx = re.compile(args.pattern, re.IGNORECASE) if args.pattern else None
    rows = []
    total_labels = 0
    with path.open(encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.rstrip("\n").split(",", 2)
            if len(parts) < 3:
                continue
            addr, kind, name = parts
            if kind != "Label" or not name.startswith("s_"):
                continue
            total_labels += 1
            m = LABEL_RE.match(name)
            if not m:
                continue
            text = m.group("text")
            label_addr = m.group("addr")
            if rx and not rx.search(text):
                continue
            rows.append((label_addr, text, addr))

    print("symbols.csv 里 s_ 开头的标签总数 = %d；命中 = %d" % (total_labels, len(rows)))
    print()
    print("%-10s %-58s %s" % ("地址", "字符串内容", "label 地址"))
    print("-" * 90)
    shown = rows if not args.limit else rows[: args.limit]
    for label_addr, text, addr in shown:
        print("%-10s %-58s %s" % (label_addr, text[:56], addr))

    if args.out:
        out = pathlib.Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text("\n".join(r[0] for r in rows) + "\n", encoding="utf-8")
        print()
        print("已写出 %d 个地址 -> %s" % (len(rows), out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
