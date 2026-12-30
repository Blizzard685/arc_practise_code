# -*- coding: utf-8 -*-
"""A1 逐物件对照：把"声明侧"与"实际侧"的每一个长物件摊开并排比较。

背景（见 计划A-无需反汇编.md · A1）：
  变速切片时"声明物量"比"实际物量"少 1（35 组夹具里 4 组）。
  此前的 `a1_diag.py` 里有一处半成品（引用了不存在的 `S.blocks_for`），
  实际上**从未**真正做出逐物件对照，所以根因一直停在"猜"。

本工具做的是真正的对照：
  声明侧 = 物件清单 → 按 [dt0,dt1] 裁剪 → §8 块数（用**裁剪后起点**所在段的原 BPM）
  实际侧 = 裁剪文本 → transform_aff(speed) → 从产物文本逐物件复算（用产物里的 BPM）

对每个长物件输出：
  idx / kind / 原区间 / 裁剪区间 / 产生产区间
  声明 BPM（裁剪起点处，原时间线）  实际 BPM（产生产起点处，产物时间线）
  声明块数                        实际块数
  len、I（两侧各自的间隔）

并统计差异来源：
  · diff_bpm  —— 两侧起点落进了不同 BPM 段
  · diff_den  —— 同样 BPM 下块数不同（缩放假说）
  · diff_kind —— 物件顺序/数量在两侧对不上

用法：
  python tools/a1_perobject.py --song cyaegha --diff 2 --start 1 --end 120 --speed 0.9
  python tools/a1_perobject.py --song cyaegha --diff 2 --start 1 --end 120 --speed 0.9 --limit 20
"""
from __future__ import annotations

import argparse
import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_report as R
import d5_speed as D
import d6_slice as S


def interval_of(bpm: float, factor: float) -> float:
    """§8 的判定块间隔 I（与 d5_report.interval_of 同口径）。"""
    b = abs(bpm)
    if b <= 0:
        return 0.0
    return ((30000.0 / b) if b < 255.0 else (60000.0 / b)) / (factor or 1.0)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="cyaegha")
    ap.add_argument("--diff", type=int, default=2)
    ap.add_argument("--start", type=int, default=1)
    ap.add_argument("--end", type=int, default=120)
    ap.add_argument("--speed", type=float, default=0.9)
    ap.add_argument("--limit", type=int, default=40, help="最多打印多少个长物件")
    ap.add_argument("--all", action="store_true", help="只打印有差异的物件")
    args = ap.parse_args()

    apk = D.find_apk()
    with zipfile.ZipFile(apk) as z:
        aff = z.read("assets/songs/%s/%d.aff" % (args.song, args.diff)).decode("utf-8", "replace")

    notes, _lines, factor, _he = S.build_inventory(aff)
    tl = S.timeline_of(aff)
    picked = S.pick_by_index(notes, args.start, args.end)
    dt0 = min(n.start for n in picked)
    dt1 = max(n.end for n in picked)

    sliced, truncated = S.cut_boundaries(aff, picked, dt0, dt1)
    declared = S.clipped_density(picked, dt0, dt1, tl, factor)
    if abs(args.speed - 1.0) > 1e-9:
        sped, st = D.transform_aff(sliced, args.speed)
    else:
        sped, st = sliced, None
    actual = D.chart_density(sped)

    print("谱面 = assets/songs/%s/%d.aff   物件 %d 个   DensityFactor = %s"
          % (args.song, args.diff, len(notes), factor))
    print("切片 = 第 %d..%d 个物件   区间 [%d, %d]   速度 %.2f   边界裁剪 %d 个"
          % (args.start, args.end, dt0, dt1, args.speed, truncated))
    print("声明 %d / 实际 %d  差 %+d" % (declared, actual, actual - declared))
    if st is not None:
        print("transform_aff：校正命中 %d / 失败 %d" % (st.fixed_ok, st.fixed_fail))
    print()

    # ---- 两侧的长物件列表
    text_long = _text_long(sped)
    picked_long = [n for n in picked if n.kind in ("hold", "arc")]

    print("长物件：产物侧 %d 条 / 清单侧 %d 条" % (len(text_long), len(picked_long)))
    if len(text_long) != len(picked_long):
        print("  ⚠️ 数量对不上 —— 物件在两条路径之间丢了/多了，先查这个")
    print()

    hdr = ("%4s %-5s %15s %15s %9s %9s %6s %6s %s"
           % ("idx", "kind", "清单区间(裁后)", "产物区间", "声明BPM", "实际BPM",
              "声明块", "实际块", "差"))
    print(hdr)
    print("-" * len(hdr))

    n_diff = 0
    d_bpm = d_den = 0
    printed = 0
    for i, (note, tobj) in enumerate(zip(picked_long, text_long)):
        kind_t, a_t, b_t, bpm_t, den_t, ntaps = tobj
        wa = max(note.start, dt0)
        wb = min(note.end, dt1)
        bpm_d = D.bpm_at(tl, wa)
        den_d = D.hold_density(wa, wb, bpm_d, factor)
        same = (den_d == den_t)
        if not same:
            n_diff += 1
            # 归因：是不是起点落进了不同 BPM 段？
            if abs(bpm_d * args.speed - bpm_t) > 1e-6:
                d_bpm += 1
            else:
                d_den += 1
        if args.all and same:
            continue
        if printed >= args.limit:
            continue
        printed += 1
        print("%4d %-5s %7d~%-7d %7d~%-7d %9.2f %9.2f %6d %6d %s"
              % (i, kind_t, wa, wb, a_t, b_t, bpm_d, bpm_t, den_d, den_t,
                 "" if same else "  <<< %+d" % (den_t - den_d)))

    print()
    print("不一致长物件 = %d（其中 起点落进不同 BPM 段 %d / 同段但块数不同 %d）"
          % (n_diff, d_bpm, d_den))

    # ---- 另一条线索：arc 尾部的 arctap 计数（声明侧只数窗口内的）
    decl_taps = sum(sum(1 for t in n.arctaps if max(n.start, dt0) <= t <= min(n.end, dt1))
                    for n in picked if n.kind == "arc")
    text_taps = sum(nt for (_k, _a, _b, _bp, _d, nt) in text_long)
    print("arctap：声明侧（窗口内）%d / 产物侧 %d" % (decl_taps, text_taps))
    return 0 if n_diff == 0 and decl_taps == text_taps else 2


def _text_long(text: str):
    """产物文本里的长物件 + 各自尾部 arctap 个数（按配对括号取）。"""
    tl = D.bpm_timeline(D.build_bpm_timeline(text))
    factor = 1.0
    in_header = True
    groups: list[bool] = []
    out = []
    for raw in text.splitlines():
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            elif s.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(s.split(":", 1)[1].strip())
                except Exception:
                    pass
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            m0 = D.STMT_RE.match(s)
            inner = ""
            if m0:
                c0 = D.stmt_close(s, m0.end() - 1)
                if c0 > m0.end() - 1:
                    inner = s[m0.end():c0]
            groups.append("noinput" in [a.strip() for a in D.split_args(inner)])
            continue
        if s in ("};", "}"):
            if groups:
                groups.pop()
            continue
        m = D.STMT_RE.match(s)
        if not m or m.group(2) not in ("hold", "arc"):
            continue
        c = D.stmt_close(s, m.end() - 1)
        if c < 0:
            continue
        try:
            a0 = int(D.split_args(s[m.end():c])[0])
            b0 = int(D.split_args(s[m.end():c])[1])
        except (ValueError, IndexError):
            continue
        bpm = D.bpm_at(tl, a0)
        den = 0 if any(groups) else D.hold_density(a0, b0, bpm, factor)
        out.append((m.group(2), a0, b0, bpm, den, len(D.ARCTAP_RE.findall(s[c + 1:]))))
    return out


if __name__ == "__main__":
    sys.exit(main())
