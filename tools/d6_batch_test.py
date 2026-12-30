# -*- coding: utf-8 -*-
"""D6-1 批量对账：切片片段「声明物量 == 实际物量」逐例验证（误差必须为 0）。

口径同 `tools/d6_pack.py`：先在原时间轴上切片，再（可选）变速。
"""
from __future__ import annotations

import argparse
import pathlib
import random
import zipfile

import d5_speed as D
import d6_slice as S


def one_case(aff_src: str, mode: str, start: int, end: int, speed: float) -> dict:
    notes, _lines, factor, _he = S.build_inventory(aff_src)
    tl = S.timeline_of(aff_src)
    if not notes:
        return {"skip": "空谱"}
    if mode == "t":
        t1 = end if end > 0 else max(n.end for n in notes)
        picked = S.pick_by_time(notes, start, t1)
        span = (start, t1)
    else:
        i1 = min(end if end > 0 else len(notes), len(notes))
        picked = S.pick_by_index(notes, max(1, start), i1)
        if not picked:
            return {"skip": "未选中物件"}
        span = (min(n.start for n in picked), max(n.end for n in picked))
    if not picked:
        return {"skip": "未选中物件"}
    declared = S.clipped_density(picked, span[0], span[1], tl, factor)
    sliced, truncated = S.cut_boundaries(aff_src, picked, span[0], span[1])
    mid = D.chart_density(sliced)
    stats = None
    if abs(speed - 1.0) > 1e-9:
        sliced, stats = D.transform_aff(sliced, speed)
    actual = D.chart_density(sliced)
    return {
        "declared": declared,
        "after_slice": mid,
        "actual": actual,
        "objects": len(picked),
        "truncated": truncated,
        "lines_in": len(aff_src.splitlines()),
        "lines_out": len(sliced.splitlines()),
        "valid": not D.validate_aff(sliced),
        "fixed_fail": (stats.fixed_fail if stats else 0),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--charts", type=int, default=60)
    ap.add_argument("--seed", type=int, default=20260930)
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if D.re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    rng = random.Random(args.seed)
    sample = rng.sample(affs, min(args.charts, len(affs)))

    fails = []
    cases = 0
    skipped = 0
    invalid = 0
    for name in sample:
        text = z.read(name).decode("utf-8", "replace")
        notes, _l, _f, _h = S.build_inventory(text)
        if not notes:
            continue
        span_end = max(n.end for n in notes)
        plans = [
            ("t", 0, min(30000, span_end), 1.0),
            ("t", 0, min(30000, span_end), 0.75),
            ("t", span_end // 3, span_end // 3 + 20000, 0.5),
            ("n", 1, 120, 1.0),
            ("n", 1, 120, 0.75),
            ("n", max(1, len(notes) // 2), max(1, len(notes) // 2) + 80, 0.90),
        ]
        for (mode, a, b, speed) in plans:
            r = one_case(text, mode, a, b, speed)
            if "skip" in r:
                skipped += 1
                continue
            cases += 1
            if not r["valid"]:
                invalid += 1
            if r["declared"] != r["actual"] or r["declared"] != r["after_slice"]:
                fails.append((name, mode, a, b, speed, r))

    print("谱面样本 = %d   用例 = %d   跳过 = %d" % (len(sample), cases, skipped))
    print("结构不合法 = %d" % invalid)
    print("物量对账失败 = %d" % len(fails))
    for (name, mode, a, b, speed, r) in fails[:20]:
        print("   %-34s %s %d-%d s=%.2f  声明 %d 切片后 %d 变速后 %d (物件 %d, 丢行 %d)"
              % (name, mode, a, b, speed, r["declared"], r["after_slice"],
                 r["actual"], r["objects"], r["lines_out"] - r["lines_in"]))
    out = pathlib.Path(__file__).resolve().parent.parent / "evidence" / "d6_batch.txt"
    out.write_text("用例 %d  失败 %d  结构不合法 %d\n" % (cases, len(fails), invalid),
                   encoding="utf-8")
    return 0 if not fails and not invalid else 2


if __name__ == "__main__":
    raise SystemExit(main())
