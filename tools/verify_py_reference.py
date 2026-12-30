# -*- coding: utf-8 -*-
"""离线对账：用 Python 参考实现算出切片/变速的结果，供与 Java 实现逐字节比对。

输入是**从平板缓存里拉下来的谱面**（E: 盘掉了，拿不到原始 APK 资源包）。
"""
from __future__ import annotations

import pathlib
import sys

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D
import d6_slice as S

SRC = pathlib.Path(r"D:\arc-work\verify\arcahv_2.aff")
OUT = pathlib.Path(r"D:\arc-work\verify")


def last_event_ms(text: str) -> int:
    """最后一个物件的结束时刻（用来核对"谱面长度 == 音频长度"）。"""
    last = 0
    for raw in text.splitlines():
        s = raw.strip()
        if not s or s.startswith("//") or s.startswith("timing") or s.startswith("scenecontrol"):
            continue
        if s.startswith("camera"):
            continue
        m = D.STMT_RE.match(s)
        if m and m.group(2) in ("arc", "hold"):
            close = D.stmt_close(s, m.end() - 1)
            args = D.split_args(s[m.end():close])
            try:
                last = max(last, int(args[1]))
            except (ValueError, IndexError):
                pass
        elif D.BARE_RE.match(s):
            close = D.stmt_close(s, s.find("("))
            args = D.split_args(s[s.find("(") + 1:close])
            try:
                last = max(last, int(args[0]))
            except (ValueError, IndexError):
                pass
    return last


def main() -> int:
    text = SRC.read_text(encoding="utf-8")
    notes, _lines, factor, _h = S.build_inventory(text)
    tl = S.timeline_of(text)
    print("源谱 = %s" % SRC.name)
    print("物件记录 = %d   全曲物量 = %d   DensityFactor = %s" % (len(notes), S.total_density(notes), factor))
    print()
    cases = [("t", 0, 30000, 1.0), ("t", 0, 30000, 0.75), ("n", 1, 120, 0.75)]
    for (mode, a, b, speed) in cases:
        if mode == "t":
            picked = S.pick_by_time(notes, a, b)
            span = (a, b)
        else:
            picked = S.pick_by_index(notes, a, b)
            span = (min(n.start for n in picked), max(n.end for n in picked))
        declared = S.clipped_density(picked, span[0], span[1], tl, factor)
        sliced, truncated = S.cut_boundaries(text, picked, span[0], span[1])
        after_slice = D.chart_density(sliced)
        out_text = sliced
        stage = ""
        if speed < 1.0:
            out_text, _st = D.transform_aff(sliced, speed)
            stage = "变速后"
        after = D.chart_density(out_text)
        name = "py_%s_%d-%d_%s.aff" % (mode, a, b, ("%.2f" % speed).replace(".", ""))
        (OUT / name).write_text(out_text, encoding="utf-8")
        print("%s 区间 %d~%d ms  @%.2f×  裁剪长物件 %d 个" % (mode, span[0], span[1], speed, truncated))
        print("   物量：声明 %d / 切片后 %d / %s %d   (差 %+d)"
              % (declared, after_slice, stage or "原速", after, after - declared))
        print("   谱面最后一个物件结束于 %d ms  ⇒ 音频时长应为 %.3f s"
              % (last_event_ms(out_text), last_event_ms(out_text) / 1000.0))
        print("   写出 %s" % name)
        print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
