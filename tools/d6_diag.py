# -*- coding: utf-8 -*-
"""D6 切片诊断：看切片前后文本到底长什么样。"""
from __future__ import annotations

import zipfile

import d5_speed as D
import d6_slice as S


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    name = "assets/songs/arcahv/2.aff"
    text = z.read(name).decode("utf-8", "replace")

    notes, lines, factor, header_end = S.build_inventory(text)
    print("notes=%d total=%d" % (len(notes), S.total_density(notes)))

    # 原始谱面里带 arctap 的 arc 行长什么样
    shown = 0
    for raw in text.splitlines():
        s = raw.strip()
        if s.startswith("arc(") and "arctap" in s:
            print("RAW_ARC: %s" % s[:160])
            shown += 1
            if shown >= 2:
                break

    picked = S.pick_by_index(notes, 1, 200)
    kinds = {}
    for n in picked:
        kinds[n.kind] = kinds.get(n.kind, 0) + 1
    print("picked kinds = %s" % kinds)
    from collections import Counter
    print("picked den hist(top5) = %s"
          % Counter(n.den for n in picked).most_common(5))

    dt0 = min(n.start for n in picked)
    dt1 = max(n.end for n in picked)
    print("dt0=%d dt1=%d" % (dt0, dt1))
    sliced, trunc = S.cut_boundaries(text, picked, dt0, dt1)
    sl = sliced.splitlines()
    print("sliced lines=%d truncated=%d" % (len(sl), trunc))
    print("density(sliced)=%d" % D.chart_density(sliced))
    print("---- first 40 lines of sliced ----")
    for raw in sl[:40]:
        print("  |%s" % raw)
    print("---- first 10 non-header sliced ----")
    cnt = 0
    for raw in sl:
        s = raw.strip()
        if s.startswith(("arc(", "hold(", "timing(", "(")):
            print("  |%s" % s[:160])
            cnt += 1
            if cnt >= 10:
                break
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
