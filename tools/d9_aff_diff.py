# -*- coding: utf-8 -*-
"""比对两份 .aff（平板生成 vs PC 参考），给出可复核的差异清单。

用法：
    python tools/d9_aff_diff.py <A.aff|A.zip> <B.aff|B.zip> [--limit 20]

判据：两份谱面**逐行完全一致**才算"平板与 PC 同源"；
不一致时打印前 N 处差异（行号 + 两侧内容），便于判断是边界裁剪差异还是实现缺陷。
"""
from __future__ import annotations

import argparse
import difflib
import pathlib
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


def load_aff(path: pathlib.Path) -> tuple[str, str]:
    if path.suffix.lower() == ".zip":
        with zipfile.ZipFile(path) as z:
            names = [n for n in z.namelist() if n.lower().endswith(".aff")]
            if not names:
                raise SystemExit(f"{path} 里没有 .aff")
            names.sort()
            return names[0], z.read(names[0]).decode("utf-8", "replace")
    return path.name, path.read_text(encoding="utf-8", errors="replace")


def shape(text: str) -> dict:
    import re

    body = text.split("\n-\n", 1)[-1]
    timing = re.findall(r"timing\((\d+),", body)
    kinds = {"tap": 0, "hold": 0, "arc": 0, "arctap": 0}
    for line in body.splitlines():
        s = line.strip()
        for k in ("hold(", "arc(", "arctap("):
            if s.startswith(k):
                kinds[k[:-1]] += 1
                break
        else:
            if s.startswith("("):
                kinds["tap"] += 1
    return {
        "lines": len(text.splitlines()),
        "timing_points": len(timing),
        "last_timing_ms": max((int(t) for t in timing), default=0),
        **kinds,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--limit", type=int, default=20)
    args = ap.parse_args()

    pa, pb = pathlib.Path(args.a), pathlib.Path(args.b)
    na, ta = load_aff(pa)
    nb, tb = load_aff(pb)
    sa, sb = shape(ta), shape(tb)
    print(f"A = {pa} [{na}]  {sa}")
    print(f"B = {pb} [{nb}]  {sb}")

    la, lb = ta.splitlines(), tb.splitlines()
    if ta == tb:
        print("RESULT: 逐行完全一致")
        return 0
    diff = list(difflib.unified_diff(la, lb, lineterm="", n=0, fromfile="A", tofile="B"))
    changes = [d for d in diff if d[:1] in "+-" and not d.startswith(("+++", "---"))]
    print(f"RESULT: 不一致（差异行 {len(changes)}）")
    for d in diff[2 : 2 + args.limit]:
        print("   ", d[:150])
    return 1


if __name__ == "__main__":
    sys.exit(main())
