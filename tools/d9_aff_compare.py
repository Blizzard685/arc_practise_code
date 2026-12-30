# -*- coding: utf-8 -*-
"""对比"平板生成的练习谱"与"源谱"，找会让引擎空指针的结构异常。"""
from __future__ import annotations

import pathlib
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D

GEN = pathlib.Path(r"D:\arc-work\verify\balor_gen.aff")


def scan(path: pathlib.Path, label: str) -> None:
    text = path.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()
    zero_long = 0
    at_outside = 0
    arc_end_before_start = 0
    bad_range = []
    timing_times = []
    nan_args = 0
    kinds = {}
    for idx, raw in enumerate(lines, 1):
        s = raw.strip()
        if not s or s.startswith("//"):
            continue
        m = D.STMT_RE.match(s)
        if not m:
            if s.startswith("(") or s == "-" or ":" in s or s in ("};", "}"):
                continue
            bad_range.append(("非语句", idx, s[:60]))
            continue
        name = m.group(2)
        kinds[name] = kinds.get(name, 0) + 1
        c = D.stmt_close(s, m.end() - 1)
        if c < 0:
            bad_range.append(("括号不配平", idx, s[:60]))
            continue
        args = D.split_args(s[m.end():c])
        if name == "timing":
            try:
                timing_times.append(int(args[0]))
            except (ValueError, IndexError):
                bad_range.append(("timing 首参非整数", idx, s[:60]))
            continue
        if name in ("hold", "arc"):
            try:
                a, b = int(args[0]), int(args[1])
            except (ValueError, IndexError):
                bad_range.append(("长物件首参非整数", idx, s[:60]))
                continue
            if b < a:
                arc_end_before_start += 1
                bad_range.append(("end<start", idx, s[:70]))
            if b == a:
                zero_long += 1
                if len(bad_range) < 40:
                    bad_range.append(("零时长", idx, s[:70]))
            if name == "arc" and len(args) >= 7:
                for v in (args[2], args[3], args[5], args[6]):
                    try:
                        f = float(v)
                    except ValueError:
                        nan_args += 1
                        continue
                    if f < -1.5 or f > 2.5:
                        if len(bad_range) < 40:
                            bad_range.append(("arc 坐标越界 %s" % v, idx, s[:60]))
            for t in D.ARCTAP_RE.findall(s[c + 1:]):
                if not (a <= int(t) <= b):
                    at_outside += 1
                    if len(bad_range) < 40:
                        bad_range.append(("arctap 在区间外 t=%s" % t, idx, s[:80]))
    dup = len(timing_times) - len(set(timing_times))
    print("=== %s (%s) ===" % (label, path.name))
    print("  行数 %d   语句类型 %s" % (len(lines), kinds))
    print("  零时长长物件 %d   end<start %d   arctap 越界 %d   timing 重复时刻 %d"
          % (zero_long, arc_end_before_start, at_outside, dup))
    print("  timing 前 6 个时刻 = %s" % sorted(timing_times)[:6])
    print("  异常样本（最多 12 条）：")
    for item in bad_range[:12]:
        print("     %-22s L%-6d %s" % item)
    print()


def main() -> int:
    for p, label in ((GEN, "平板生成"), ):
        if p.is_file():
            scan(p, label)
        else:
            print("缺文件:", p)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
