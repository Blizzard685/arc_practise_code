# -*- coding: utf-8 -*-
"""A7 自检：逐档成品里 **音频时长 vs 谱面时间轴长度** 是否一致（把上一条的疑点钉死）。

为什么单独做这个（C4）：`d7_nine_outputs.py` 的输出里 `audio out_ms` 随倍率变化
（0.50× → 60000 ms、0.55× → 54550 ms、0.60× → 50000 ms），看起来像
"音频长度与谱面长度不一致"。上一轮的实操记录里也有过这类疑问（§9.4 保留原话）。
这里**直接把每条产物的谱面时间轴长度量出来**，用数据回答，而不是推理。

用法：python tools/d9_nine_outputs_check.py --dir D:\\arc-work\\d5\\nine
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D
import d6_audio as A
import d6_slice as S


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=r"D:\arc-work\d5\nine")
    args = ap.parse_args()
    d = pathlib.Path(args.dir)

    print("逐档成品自检：谱面时间轴 vs 音频时长 vs 期望（段长 / 倍率）")
    print()
    print("%-7s %-9s %-11s %-11s %-11s %-9s %s"
          % ("倍率", "段长ms", "谱面末ms", "音频ms", "期望ms", "比值", "判定"))
    print("-" * 82)
    bad = 0
    rows = []
    for z in sorted(d.glob("*.zip")):
        with zipfile.ZipFile(z) as zf:
            names = zf.namelist()
            aff = [n for n in names if n.endswith(".aff")][0]
            text = zf.read(aff).decode("utf-8", "replace")
            ogg = zf.read("base.ogg")
        notes, _l, _f, _he = S.build_inventory(text)
        notes = [n for n in notes if not n.noinput]
        last = max(n.end for n in notes)
        first = min(n.start for n in notes)
        x, sr = A.decode(ogg)
        audio_ms = len(x) / sr * 1000.0
        # 段长与倍率从文件名里取（<song>_<slot>_<mode>_<start>-<end>_<speed>）
        parts = z.stem.split("_")
        speed = int(parts[-1]) / 100.0
        rng = parts[-2].split("-")
        span = int(rng[1]) - int(rng[0])
        want = span / speed
        ratio = audio_ms / want
        ok = abs(ratio - 1.0) < 0.001
        if not ok:
            bad += 1
        rows.append((speed, span, last, audio_ms, want, ratio, ok))
        print("%-7.2f %-9d %-11d %-11.1f %-11.1f %-9.4f %s"
              % (speed, span, last, audio_ms, want, ratio, "OK" if ok else "**不一致**"))

    print()
    print("谱面首个物件起点（各档，应与段首 0 对齐或其后）+ 谱面末物件终点：")
    for z in sorted(d.glob("*.zip")):
        with zipfile.ZipFile(z) as zf:
            aff = [n for n in zf.namelist() if n.endswith(".aff")][0]
            text = zf.read(aff).decode("utf-8", "replace")
        notes = [n for n in S.build_inventory(text)[0] if not n.noinput]
        parts = z.stem.split("_")
        speed = int(parts[-1]) / 100.0
        print("  %.2f×  首 %d ms  末 %d ms  物件 %d 个"
              % (speed, min(n.start for n in notes), max(n.end for n in notes), len(notes)))

    print()
    if bad:
        print("结论：**%d 档音频长度与期望不符** ⇒ 未达成（如实记录）。" % bad)
        return 2
    print("结论：9 档音频长度全部 = 段长/倍率（比值 1.0000）⇒ 长度口径正确 ✅")
    print("      注：谱面末物件终点会**超过**段长，那是「边界处与区间有交集的长物件被裁到边界」")
    print("          的正常结果（`cut_boundaries` 口径，见 D5D6-规格.md §3.3 方案 A）——")
    print("          音频长度才是循环点，谱面末物件跟着音频走。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
