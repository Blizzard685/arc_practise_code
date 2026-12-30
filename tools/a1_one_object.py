# -*- coding: utf-8 -*-
"""A1 单物件深挖：把 idx=50（cyaegha/FTR, 1-120, 0.9x）这一个 arc 的两侧算式全部打印。

只读，不改任何代码路径。
"""
from __future__ import annotations

import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D
import d6_slice as S

SONG, DIFF, I0, I1, SPEED = "cyaegha", 2, 1, 120, 0.9

apk = D.find_apk()
with zipfile.ZipFile(apk) as z:
    aff = z.read("assets/songs/%s/%d.aff" % (SONG, DIFF)).decode("utf-8", "replace")

notes, _l, factor, _he = S.build_inventory(aff)
tl = S.timeline_of(aff)
picked = S.pick_by_index(notes, I0, I1)
dt0 = min(n.start for n in picked)
dt1 = max(n.end for n in picked)
sliced, _tr = S.cut_boundaries(aff, picked, dt0, dt1)

print("DensityFactor =", factor)
print("原谱 timing（前 12 条）:", tl[:12])
print()

# 目标物件：清单侧第 50 个长物件
long_notes = [n for n in picked if n.kind in ("hold", "arc")]
n50 = long_notes[50]
print("清单侧长物件[50]: kind=%s start=%d end=%d arctaps=%s"
      % (n50.kind, n50.start, n50.end, n50.arctaps))
wa, wb = max(n50.start, dt0), min(n50.end, dt1)
bpm_d = D.bpm_at(tl, wa)
print("  裁剪后 [%d,%d] len=%d   bpm_at(start)=%r" % (wa, wb, wb - wa, bpm_d))
print("  D.hold_density -> %d" % D.hold_density(wa, wb, bpm_d, factor))
print("  I(30000/|bpm|) = %.10f" % (30000.0 / abs(bpm_d)))
print("  len/I = %.10f  ceil-1 = %d" % ((wb - wa) / (30000.0 / abs(bpm_d)),
                                        __import__("math").ceil((wb - wa) / (30000.0 / abs(bpm_d))) - 1))
print()

# transform 侧的内部量（照抄 transform_aff 的算式）
snap = D.build_timing_snap(sliced, SPEED)
tl_orig = D.build_bpm_timeline(sliced)
tl_new = sorted((D.scale_event_time(t, SPEED, snap), round(b * SPEED, 2)) for (t, b) in tl_orig)
print("sliced timing(tl_orig) 前 8:", tl_orig[:8])
print("tl_new               前 8:", tl_new[:8])
print()

# 在切片文本里找这条 arc（按裁剪后的相对时刻）
target_line = None
for raw in sliced.splitlines():
    s = raw.strip()
    if not s.startswith("arc("):
        continue
    m = D.STMT_RE.match(s)
    c = D.stmt_close(s, m.end() - 1)
    args = D.split_args(s[m.end():c])
    try:
        a0, b0 = int(args[0]), int(args[1])
    except (ValueError, IndexError):
        continue
    if abs(a0 - (wa - dt0)) <= 2 and abs(b0 - (wb - dt0)) <= 2:
        target_line = (s, a0, b0)
        break

if target_line:
    s, a0, b0 = target_line
    print("切片文本里对应的行:", s[:120])
    print("  相对时刻 [%d,%d] len=%d  (原 %d~%d 平移 -%d)"
          % (a0, b0, b0 - a0, wa, wb, dt0))
    bpm0_at = D._bpm_lookup(tl_orig, a0, snap)
    beat0 = 60000.0 / abs(bpm0_at)
    tgt = D._blocks(b0 - a0, beat0, factor, bpm0_at)
    print("  transform 侧的原谱目标: bpm0_at=%r beat0=%.10f  target_blocks=%d"
          % (bpm0_at, beat0, tgt))
    len1 = int(round((b0 - a0) / SPEED))
    a1 = D.scale_event_time(a0, SPEED, snap)
    bpm1_at = D._bpm_lookup(tl_new, a1, snap)
    print("  len1=round(%d/%.2f)=%d   a1=%d   bpm1_at=%r" % (b0 - a0, SPEED, len1, a1, bpm1_at))
    if abs(bpm1_at) > 1e-9:
        beat1 = 60000.0 / abs(bpm1_at)
        print("  beat1=%.10f  _blocks(len1)=%d"
              % (beat1, D._blocks(len1, beat1, factor, bpm1_at)))
        newlen, ok = D.fix_length(len1, beat1, factor, tgt, bpm1_at)
        print("  fix_length -> len=%d ok=%s  _blocks=%d"
              % (newlen, ok, D._blocks(newlen, beat1, factor, bpm1_at)))
        print("  I1 = 30000/|bpm1_at| = %.10f   newlen/I1 = %.10f"
              % (30000.0 / abs(bpm1_at), newlen / (30000.0 / abs(bpm1_at))))
        print("  ceil(newlen/I1)-1 = %d"
              % (__import__("math").ceil(newlen / (30000.0 / abs(bpm1_at))) - 1))
else:
    print("切片文本里没找到对应行")

# ---- 真正生成的产物里，按产物区间找这条 arc
sped, _st = D.transform_aff(sliced, SPEED)
print()
print("=== 产物文本里落在 19333~20000 附近的 arc（即对照表 idx=50 那条） ===")
for raw in sped.splitlines():
    s2 = raw.strip()
    if not s2.startswith("arc("):
        continue
    m2 = D.STMT_RE.match(s2)
    c2 = D.stmt_close(s2, m2.end() - 1)
    try:
        aa, bb = int(D.split_args(s2[m2.end():c2])[0]), int(D.split_args(s2[m2.end():c2])[1])
    except (ValueError, IndexError):
        continue
    if 19000 <= aa <= 19600:
        print("  ", s2[:130])
        print("     起点 %d 终点 %d len=%d  I1=166.6666667  ceil(len/I1)-1=%d"
              % (aa, bb, bb - aa,
                 __import__("math").ceil((bb - aa) / (30000.0 / 180.0)) - 1))

