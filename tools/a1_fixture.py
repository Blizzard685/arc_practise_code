# -*- coding: utf-8 -*-
"""A1 回归夹具（35 组：5 张谱 × 7 档速度）—— 声明物量 vs 实际物量。

这就是 计划A-无需反汇编.md · A1 里反复提到的"35 组夹具"。
每改一次口径都必须跑它（**每改一步跑一次**，不许跳）。

输出格式（与 evidence/a1_speed.txt、a1_revert.txt 一致）：
  OK/DIFF <song> n <i0>-<i1> <speed>: 声明 X / 实际 Y

用法：
  python tools/a1_fixture.py                 # 全跑
  python tools/a1_fixture.py --verbose       # 附上弧尾处理计数
"""
from __future__ import annotations

import argparse
import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D
import d6_slice as S

# 5 张谱 × 物量区间（与 a1_speed.txt / a1_revert.txt 对齐）
SONGS = [
    ("cyaegha", 2, 1, 120),
    ("cyaegha", 2, 1, 300),
    ("tempestissimo", 2, 1, 200),
    ("sheriruth", 2, 1, 150),
    ("ifi", 2, 1, 100),
]
SPEEDS = [1.0, 0.95, 0.9, 0.85, 0.8, 0.75, 0.5]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--speed", type=float, default=0.0, help="只跑某一档速度")
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)

    speeds = [args.speed] if args.speed else SPEEDS
    total = 0
    diffs = 0
    shifted = extended = forced = 0
    for (song, diff, i0, i1) in SONGS:
        name = "assets/songs/%s/%d.aff" % (song, diff)
        try:
            aff = z.read(name).decode("utf-8", "replace")
        except KeyError:
            print("missing %s" % song)
            continue
        notes, _l, factor, _he = S.build_inventory(aff)
        tl = S.timeline_of(aff)
        picked = S.pick_by_index(notes, i0, i1)
        dt0 = min(n.start for n in picked)
        dt1 = max(n.end for n in picked)
        sliced, _tr = S.cut_boundaries(aff, picked, dt0, dt1)
        declared = S.clipped_density(picked, dt0, dt1, tl, factor)

        for s in speeds:
            total += 1
            if abs(s - 1.0) > 1e-9:
                sped, st = D.transform_aff(sliced, s)
                shifted += st.arctap_shifted
                extended += st.arctap_extended
                forced += st.arctap_forced
            else:
                sped, st = sliced, None
            actual = D.chart_density(sped)
            probs = D.validate_aff(sped)
            ok = actual == declared and not probs
            if not ok:
                diffs += 1
            extra = ""
            if args.verbose and st is not None:
                extra = "   [弧尾 平移%d 延长%d 被迫%d 校正%d/%d]" % (
                    st.arctap_shifted, st.arctap_extended, st.arctap_forced,
                    st.fixed_ok, st.fixed_fail)
            print("%s %-14s n %d-%d %.2f: 声明 %d / 实际 %d%s%s"
                  % ("OK  " if ok else "DIFF", song, i0, i1, s, declared, actual,
                     "" if ok else "   <<< 结构:%s" % (probs[:1] or ""), extra))

    print()
    print("夹具共 %d 组，不一致 %d 组" % (total, diffs))
    print("弧尾处理累计：平移 %d / 延长(块数不变) %d / 被迫延长(块数变化) %d"
          % (shifted, extended, forced))
    return 0 if diffs == 0 else 2


if __name__ == "__main__":
    sys.exit(main())
