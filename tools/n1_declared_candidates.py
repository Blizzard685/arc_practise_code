# -*- coding: utf-8 -*-
r"""N1 之后的**物量对账声明口径**该怎么算 —— 全量数值对比。

需求方（2026-10-09）选了"对账改成新口径下重算"。本脚本把三种候选口径全量算一遍，
看哪一种能跟"产物实际块数"对上（对不上的部分是不是只剩 ±1 ms 取整噪声）：

  候选 A（源锚定）：声明 = Σ blocks(L0, bpm0, factor)                      ← 现行实现
  候选 B（时间映射）：声明 = Σ blocks(round(L0/s), bpm0, factor)           ← "把源结构按倍率映射"
  候选 C（块数映射）：声明 = Σ round(blocks(L0, bpm0, factor) / s)          ← 把源块数按倍率换算

对照物（产物实际）：实际 = Σ blocks(L0_out, bpm0, factor)，其中 L0_out = round((end'-start'))
且 end'-start' 由 `SpeedTransform` 的 `len1 = round((b0-a0)/s)` 给出（= round(L0/s)）。

⇒ 候选 B 与"实际"用的是同一个式子，差别只可能来自 a1 的取整与 timing 段归属。
本脚本直接把两条都算出来，逐条统计"差多少、差在哪"。

用法：python tools\n1_declared_candidates.py
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import math
import os
import sys
import zipfile
from collections import Counter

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
    ap.add_argument("--speeds", default="0.50,0.74,0.90")
    args = ap.parse_args()
    speeds = [float(x) for x in args.speeds.split(",") if x.strip()]

    vs = load_validator()
    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]

    # 每条长条/音弧：A/B/C 与"实际"的差
    diff = {s: Counter() for s in speeds}
    n_notes = 0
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
                    continue
                n_notes += 1
                L0 = n.end - n.start
                bpm0 = vs.bpm_at(tl, n.start)
                if abs(bpm0) < 1e-9:
                    continue          # BPM 0 段：块数恒 0，无区分度
                A = blocks(L0, bpm0, factor)
                for s in speeds:
                    L1 = int(round(L0 / s))
                    B = blocks(L1, bpm0, factor)
                    C = int(round(A / s))
                    diff[s]["B-%d" % (B - A)] += 1
                    diff[s]["C-%d" % (C - A)] += 1

    print("样本：长条/音弧 %d 条（全量官方 1830 张谱面）" % n_notes)
    for s in speeds:
        b = {k[2:]: v for k, v in diff[s].items() if k.startswith("B-")}
        c = {k[2:]: v for k, v in diff[s].items() if k.startswith("C-")}
        tot_b = sum(v for k, v in b.items() if k != "0")
        tot_c = sum(v for k, v in c.items() if k != "0")
        print()
        print("倍率 %.2f：" % s)
        print("  候选 B（时间映射）与实际不同的条数 = %d / %d" % (tot_b, n_notes))
        print("     差值分布（前 8）：%s" % dict(sorted(b.items(), key=lambda kv: -kv[1])[:8]))
        print("  候选 C（块数映射）与实际不同的条数 = %d / %d" % (tot_c, n_notes))
        print("     差值分布（前 8）：%s" % dict(sorted(c.items(), key=lambda kv: -kv[1])[:8]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
