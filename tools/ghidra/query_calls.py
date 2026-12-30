# -*- coding: utf-8 -*-
"""B1 探路：把 calls.csv 当查询引擎用（不用再跑 Ghidra）。

用法：
  python tools/ghidra/query_calls.py --callee 00a28590            # 谁调用了它
  python tools/ghidra/query_calls.py --caller 00a28590           # 它调用了谁
  python tools/ghidra/query_calls.py --callee-name FUN_01315ac4  # 按名字查（同上）
  python tools/ghidra/query_calls.py --functions FUN_00a28590    # 在 functions.csv 里查函数信息
"""
from __future__ import annotations

import argparse
import pathlib
import sys

OUT = pathlib.Path(r"E:\arc-work\re\out")


def scan(path: pathlib.Path, want_col: int, needle: str, limit: int):
    hits = []
    with path.open(encoding="utf-8", errors="replace") as f:
        for i, line in enumerate(f):
            if i == 0:
                continue
            parts = line.rstrip("\n").split(",")
            if len(parts) < 4:
                continue
            if needle.lower() in parts[want_col].lower():
                hits.append(parts)
                if limit and len(hits) >= limit:
                    break
    return hits


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(OUT))
    ap.add_argument("--calls", default="calls.csv")
    ap.add_argument("--functions", default="functions.csv")
    ap.add_argument("--callee", default="", help="查「谁调用它」（callee 地址/名字）")
    ap.add_argument("--caller", default="", help="查「它调用了谁」（caller 地址/名字）")
    ap.add_argument("--functions-query", default="", help="在 functions.csv 里查这个名字")
    ap.add_argument("--limit", type=int, default=60)
    args = ap.parse_args()

    root = pathlib.Path(args.out)
    calls = root / args.calls
    funcs = root / args.functions
    if not calls.is_file():
        print("找不到 %s" % calls)
        return 1

    if args.callee:
        # caller,caller_name,callee,callee_name  → 只看 callee 列（2/3）
        print("=== 谁调用了 %s ===" % args.callee)
        seen = set()
        for parts in scan(calls, 2, args.callee, 0) + scan(calls, 3, args.callee, 0):
            key = (parts[0], parts[1])
            if key in seen:
                continue
            seen.add(key)
            print("  %s  %s" % (parts[0], parts[1]))
            if len(seen) >= args.limit:
                break
        if not seen:
            print("  （没有命中）")

    if args.caller:
        print("=== %s 调用了谁 ===" % args.caller)
        seen = set()
        for parts in scan(calls, 0, args.caller, 0) + scan(calls, 1, args.caller, 0):
            key = (parts[2], parts[3])
            if key in seen:
                continue
            seen.add(key)
            print("  %s  %s" % (parts[2], parts[3]))
            if len(seen) >= args.limit:
                break
        if not seen:
            print("  （没有命中）")

    if args.functions_query:
        print("=== functions.csv 里含 %s ===" % args.functions_query)
        if not funcs.is_file():
            print("找不到 %s" % funcs)
            return 1
        n = 0
        with funcs.open(encoding="utf-8", errors="replace") as f:
            for i, line in enumerate(f):
                if i == 0:
                    continue
                if args.functions_query.lower() in line.lower():
                    print("  %s" % line.rstrip())
                    n += 1
                    if n >= args.limit:
                        break
        if n == 0:
            print("  （没有命中）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
