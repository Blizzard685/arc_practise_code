# -*- coding: utf-8 -*-
r"""物量对账：**把"声明值"定义成最终谱面的同一套公式算出来的值**，看残差还剩多少。

背景：需求方 2026-10-09 选了"对账改成新口径下重算"。
  现行实现把"声明"算在**源谱**上（`clippedDensity`：源时长 + 源 BPM），
  把"实际"算在**产物**上；BPM 不再随倍率缩放之后这两条口径必然发散
  （`tools/n1_declared_candidates.py` 已量化：0.5× 时 545509/816831 条对不上）。

本脚本验证一条更强的口径：
  **声明 = 在"切片后、变速前"的谱面上用同一套判据算出的块数**
  **实际 = 在"变速后"的谱面上用同一套判据算出的块数**
  两者只差"时间轴按 1/s 拉长"这一个变量 ⇒ 残差应当只剩取整噪声。

用法：
    python tools\n1_declared_selfcheck.py            # 全量
    python tools\n1_declared_selfcheck.py --limit 60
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


def density_holds(text: str, vs) -> list[tuple[int, int, float]]:
    """(start, end, bpmAtStart) 逐条长条/音弧 —— 只取 hold/arc。"""
    notes, tl, factor = vs.build_inventory(text)
    out = []
    for n in notes:
        if n.kind == "tap":
            continue
        out.append((n.start, n.end, vs.bpm_at(tl, n.start)))
    return out, factor


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", default=r"D:\arc-work\ui\arc_v2base_a8e056e8.apk")
    ap.add_argument("--speeds", default="0.50,0.74,0.90")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()
    speeds = [float(x) for x in args.speeds.split(",") if x.strip()]

    vs = load_validator()
    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]
    if args.limit:
        songs = songs[: args.limit]

    for s in speeds:
        residual = Counter()          # 逐条 (declared - actual) 的分布
        charts = 0
        n_notes = 0
        for song in songs:
            for d in song.get("difficulties", []):
                rc = d.get("ratingClass")
                try:
                    text = z.read("assets/songs/%s/%d.aff" % (song["id"], rc)).decode("utf-8", "replace")
                except KeyError:
                    continue
                charts += 1
                notes, tl, factor = vs.build_inventory(text)
                if not notes:
                    continue
                t1 = max(n.end for n in notes)
                picked = vs.pick_by_time(notes, 0, t1)
                sliced, _ = vs.cut_boundaries(text, picked, 0, t1, True)
                transformed = vs.speed_transform(sliced, s, scale_bpm=False, use_fix_length=False)

                pre, factor_pre = density_holds(sliced, vs)
                post, factor_post = density_holds(transformed, vs)
                if len(pre) != len(post):
                    residual["len-mismatch"] += 1
                    continue
                for (a0, b0, k0), (a1, b1, k1) in zip(pre, post):
                    n_notes += 1
                    dec = blocks(b0 - a0, k0, factor_pre)
                    act = blocks(b1 - a1, k1, factor_post)
                    residual["%+d" % (dec - act)] += 1
        tot_bad = sum(v for k, v in residual.items() if k not in ("+0", "len-mismatch"))
        print()
        print("倍率 %.2f：谱面 %d 张、长条/音弧 %d 条" % (s, charts, n_notes))
        print("  声明(切片后变速前) vs 实际(变速后) 不同的条数 = %d" % tot_bad)
        print("  残差分布（前 10）：%s" % dict(sorted(residual.items(), key=lambda kv: -kv[1])[:10]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
