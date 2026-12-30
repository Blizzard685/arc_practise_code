# -*- coding: utf-8 -*-
"""A1 诊断：物量模式下"声明 251 / 实际 252"差在哪里。

思路：把两条路径的**逐物件**结果摊开对比
  · 声明侧 = 物件清单 + 裁剪（clipped_density 的口径）
  · 实际侧 = 生成出来的谱面文本再算一遍（d5_report.object_densities）
找出到底多算/少算了哪一个物件、哪一个字段。

用法：python tools/a1_diag.py --song cyaegha --diff 2 --start 1 --end 120 --speed 0.9
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_report as R
import d5_speed as D
import d6_slice as S


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="cyaegha")
    ap.add_argument("--diff", type=int, default=2)
    ap.add_argument("--start", type=int, default=1)
    ap.add_argument("--end", type=int, default=120)
    ap.add_argument("--speed", type=float, default=0.9)
    args = ap.parse_args()

    apk = D.find_apk()
    with zipfile.ZipFile(apk) as z:
        aff = z.read(f"assets/songs/{args.song}/{args.diff}.aff").decode("utf-8", "replace")

    notes, lines, factor, header_end = S.build_inventory(aff)
    tl = S.timeline_of(aff)
    picked = S.pick_by_index(notes, args.start, args.end)
    span = (min(n.start for n in picked), max(n.end for n in picked))
    print(f"picked={len(picked)}  span={span}")

    declared = S.clipped_density(picked, span[0], span[1], tl, factor)
    sliced, truncated = S.cut_boundaries(aff, picked, span[0], span[1])
    if abs(args.speed - 1.0) > 1e-9:
        sliced, _ = D.transform_aff(sliced, args.speed)
    actual = D.chart_density(sliced)
    print(f"声明 {declared} / 实际 {actual} / truncated={truncated}")

    # 逐物件摊开：文本侧
    text_objs = R.object_densities(sliced)
    body = sliced.split("\n-\n", 1)[-1]
    print(f"\n文本里的物件（前 8 条）与累计：")
    total = 0
    for i, (kind, a, b, bpm, den) in enumerate(text_objs[:8]):
        total += den
        print(f"  [{i}] {kind:6} {a:7}~{b:7} bpm={bpm:8} den={den}")
    print(f"  文本物件总数 {len(text_objs)}，物量合计 {sum(o[4] for o in text_objs)}")

    # 逐物件摊开：清单侧（沿用 clipped_density 的分组口径）
    print(f"\n清单侧物件数 {len(picked)}（含被裁剪的）")

    # ---- 关键：把"长物件"按顺序对齐比较，找出第一个不一致的物件
    text_long = [o for o in text_objs if o[0] in ("arc", "hold")]
    picked_long = [n for n in picked if n.kind in ("arc", "hold")]
    print(f"长物件：文本 {len(text_long)} vs 清单 {len(picked_long)}")
    # 清单侧逐物件用 §8 规则算一遍（按裁剪后的长度、起点 BPM）
    tl_eff = tl
    diff_found = False
    for i, (obj, note) in enumerate(zip(text_long, picked_long)):
        kind_t, a_t, b_t, bpm_t, den_t = obj
        a = max(note.start, span[0])
        b = min(note.end, span[1])
        # 文本里的时间已被 speed 缩放过，比较前先换算回未缩放口径
        den_decl = S.blocks_for(kind_t, a, b, note_bpm(tl_eff, a), factor) \
            if hasattr(S, "blocks_for") else None
        if den_decl is None:
            break
        if den_decl != den_t:
            print(f"  ✅ 第一处不一致 idx={i}: 文本 {kind_t} {a_t}~{b_t} bpm={bpm_t} den={den_t}"
                  f"  |  清单 {note.kind} {a}~{b} 判定块={den_decl}"
                  f"  |  len={b - a} I={30000.0 / note_bpm(tl_eff, a):.2f}")
            diff_found = True
            break
    if not diff_found:
        print("  （逐物件对齐未发现差异：差异可能来自 tap/arctap 的计数口径）")
    return 0


def note_bpm(tl, t):
    """t 时刻生效的 BPM。"""
    bpm = 0.0
    for row in tl:
        if row[0] <= t:
            bpm = row[1]
    return bpm


if __name__ == "__main__":
    sys.exit(main())
