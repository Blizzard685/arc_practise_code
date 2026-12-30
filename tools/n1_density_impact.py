# -*- coding: utf-8 -*-
r"""N1 口径改动对"物量块数对账"的影响 —— 全量数值证明。

背景（2026-10-09，需求方口径 N1）：
  现行实现是 `timing.bpm' = bpm × s`；改成"只拉伸时间轴"之后 BPM 不再缩放。
  `SpeedTransform.fixLength` 当年就是为"缩 BPM 会让块数变"而写的，
  所以必须先证明：**BPM 不缩放时，块数判据整体不变**（只差 1 ms 取整），
  否则不能停用 fixLength。

判据（与 `PracticeGenerator.blocks()` 同口径）：
  块数 = 0                       L <= 0 或 |bpm| < 1e-9
       = 1                       L <= I
       = ceil(L / I) - 1         否则
  I = (|bpm| >= 255 ? 60000 : 30000) / |bpm| / factor

对比：
  源侧  target = blocks(L0, bpm0, factor)
  新口径 blocks(L0/s 取整, bpm0, factor)     ← 倍率 s 下"只拉伸时间轴"
  旧口径 blocks(L0/s 取整, bpm0×s, factor)   ← 现行实现（作对照）

用法：
    python tools\n1_density_impact.py
    python tools\n1_density_impact.py --speeds 0.50,0.74,0.90
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import math
import os
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))


def load_validator():
    spec = importlib.util.spec_from_file_location("vs", os.path.join(HERE, "validate_slice_all.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules["vs"] = mod
    spec.loader.exec_module(mod)
    return mod


def blocks(length: int, bpm: float, factor: float) -> int:
    b = abs(bpm)
    if b < 1e-9 or length <= 0:
        return 0
    interval = (60000.0 / b) if b >= 255.0 else (30000.0 / b)
    if factor > 0:
        interval /= factor
    if length <= interval:
        return 1
    return int(math.ceil(length / interval)) - 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", default=r"D:\arc-work\ui\arc_v2base_a8e056e8.apk")
    ap.add_argument("--speeds", default="0.50,0.55,0.60,0.65,0.70,0.74,0.75,0.80,0.85,0.90,0.95")
    args = ap.parse_args()
    speeds = [float(x) for x in args.speeds.split(",") if x.strip()]

    vs = load_validator()
    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]

    # 每档倍率：taps 总数 / 长条总数 / 新口径下"块数变了"的长条数 / 旧口径下的 / 最大偏差
    stats = {s: {"arcs": 0, "new_diff": 0, "old_diff": 0, "max_new": 0, "max_old": 0}
             for s in speeds}
    taps = 0

    for song in songs:
        for d in song.get("difficulties", []):
            rc = d.get("ratingClass")
            try:
                text = z.read("assets/songs/%s/%d.aff" % (song["id"], rc)).decode("utf-8", "replace")
            except KeyError:
                continue
            notes, tl, factor = vs.build_inventory(text)
            for n in notes:
                if n.kind == "tap":
                    taps += 1
                    continue
                L0 = n.end - n.start
                bpm0 = vs.bpm_at(tl, n.start)
                target = blocks(L0, bpm0, factor)
                for s in speeds:
                    st = stats[s]
                    st["arcs"] += 1
                    L_new = int(round(L0 / s))
                    b_new = blocks(L_new, bpm0, factor)
                    b_old = blocks(L_new, bpm0 * s, factor)
                    if b_new != target:
                        st["new_diff"] += 1
                        st["max_new"] = max(st["max_new"], abs(b_new - target))
                    if b_old != target:
                        st["old_diff"] += 1
                        st["max_old"] = max(st["max_old"], abs(b_old - target))
            if "timinggroup" in text and False:
                pass

    print("全量长条/音弧样本：%d" % stats[speeds[0]]["arcs"])
    print()
    print("| 倍率 | 新口径（BPM 不缩放）块数变的条数 | 旧口径（BPM×s）块数变的条数 | 新口径最大偏差 | 旧口径最大偏差 |")
    print("|---|---|---|---|---|")
    for s in speeds:
        st = stats[s]
        print("| %.2f | %d | %d | %d | %d |" % (s, st["new_diff"], st["old_diff"],
                                                 st["max_new"], st["max_old"]))
    print()
    tot_new = sum(stats[s]["new_diff"] for s in speeds)
    tot_old = sum(stats[s]["old_diff"] for s in speeds)
    print("合计：新口径 %d 条 / 旧口径 %d 条" % (tot_new, tot_old))
    print("⇒ 结论：%s" % ("新口径的差异比旧口径小" if tot_new < tot_old else "新口径并没有更小，需要重新考虑 fixLength"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
