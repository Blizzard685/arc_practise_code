"""验证：物量不一致是否来自我的算法（timinggroup 未隔离），而非变换本身。

做法：
  对不一致的谱面，分别用两种口径算物量
    A) 全局时间线（当前实现，把所有 timing 混一起）—— 很可能是错的
    B) 只统计【不在任何 timinggroup 内】的物件，且只用组外 timing
  若变换前后在 B 口径下完全一致，则说明变换正确、算法有 bug。
"""
from __future__ import annotations

import collections
import math
import re
import sys

import d5_speed as D


def parse_lines(text: str):
    """把谱面按行解析，标记每行是否在 timinggroup 块内。"""
    out = []
    in_header = True
    depth = 0
    for raw in text.splitlines():
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            out.append(("header", s, 0))
            continue
        if s.startswith("timinggroup"):
            depth += 1
            out.append(("group_open", s, depth))
            continue
        if s in ("};", "}"):
            out.append(("group_close", s, depth))
            depth = max(0, depth - 1)
            continue
        out.append(("stmt", s, depth))
    return out


def density_split(text: str):
    """返回 (组外物量, 组内物量)。组外只用组外 timing。"""
    rows = parse_lines(text)
    outer_timing = []
    outer_items = []
    inner_items = 0
    factor = 1.0

    for kind, s, depth in rows:
        if kind == "header":
            if s.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(s.split(":", 1)[1].strip())
                except Exception:
                    pass
            continue
        if kind != "stmt" or not s or s.startswith("//"):
            continue
        m = D.STMT_RE.match(s)
        bare = False
        if not m:
            m2 = D.BARE_RE.match(s)
            if not m2:
                continue
            bare = True
        close = s.rfind(")")
        if close < 0:
            continue
        if bare:
            args = D.split_args(s[s.find("(") + 1: close])
            name = "tap"
        else:
            name = m.group(2)
            args = D.split_args(s[m.end():close])
        try:
            if name == "timing" and len(args) >= 2:
                if depth == 0:
                    outer_timing.append((int(args[0]), float(args[1])))
            elif name in ("hold", "arc") and len(args) >= 2:
                if depth == 0:
                    outer_items.append((name, int(args[0]), int(args[1])))
                else:
                    inner_items += 1
            elif name == "tap":
                if depth != 0:
                    inner_items += 1
        except (ValueError, IndexError):
            continue

    tl = D.bpm_timeline(outer_timing)
    total = 0
    for (n, a, b) in outer_items:
        total += D.hold_density(a, b, D.bpm_at(tl, a), factor)
    return total, len(outer_items), inner_items


def main() -> int:
    apk = D.find_apk()
    import zipfile
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    if len(sys.argv) > 1:
        affs = affs[: int(sys.argv[1])]

    bad_global = 0
    bad_split = 0
    with_groups = 0
    examples = []

    for name in affs:
        text = z.read(name).decode("utf-8", "replace")
        new, _ = D.transform_aff(text, 0.75)

        g0 = D.chart_density(text)
        g1 = D.chart_density(new)
        if g0 != g1:
            bad_global += 1

        o0, n0, i0 = density_split(text)
        o1, n1, i1 = density_split(new)
        if i0 or i1:
            with_groups += 1
        if o0 != o1 or n0 != n1 or i0 != i1:
            bad_split += 1
            if len(examples) < 8:
                examples.append((name, (o0, n0, i0), (o1, n1, i1)))

    print("谱面数 =", len(affs))
    print("含 timinggroup 的谱面 =", with_groups)
    print()
    print("口径 A（全局时间线，当前实现）不一致 =", bad_global)
    print("口径 B（组外/组内隔离）    不一致 =", bad_split)
    print()
    for name, a, b in examples:
        print("  %-42s 原(外%d 物件%d 内%d) -> 新(外%d 物件%d 内%d)"
              % (name, a[0], a[1], a[2], b[0], b[1], b[2]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
