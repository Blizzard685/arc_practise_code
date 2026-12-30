"""诊断物量不一致的根因：取单张谱、单个物件，打印变换前后的精确数值。

问题：变速后物量应守恒（L/I 不变），但实测不一致。
本脚本核对：(a) 我算的变换后物量  (b) 用"取整后的 L'/I'"独立复算  (c) 差异来自哪。
"""
from __future__ import annotations

import math
import pathlib
import re
import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    target = "assets/songs/acheron/1.aff"
    text = z.read(target).decode("utf-8", "replace")
    s = 0.75

    print("谱面 =", target)
    print("速度 =", s)
    print()

    new, st = D.transform_aff(text, s)
    print("语句行数 =", st.lines, " 改写 =", st.rewritten)
    print("AudioOffset =", st.audio_offset, " DensityFactor =", st.density_factor)
    print()

    d0 = D.chart_density(text)
    d1 = D.chart_density(new)
    print("物量：原 %d  新 %d  差 %+d" % (d0, d1, d1 - d0))
    print()

    # 逐个 hold / arc 对照
    def collect(txt):
        timings, items = [], []
        in_header = True
        for raw in txt.splitlines():
            line = raw.strip()
            if in_header:
                if line == "-":
                    in_header = False
                continue
            if not line or line.startswith("//") or line.startswith("timinggroup"):
                continue
            m = D.STMT_RE.match(line)
            if not m:
                continue
            name = m.group(2)
            close = line.rfind(")")
            if close <= m.end() - 1:
                continue
            args = D.split_args(line[m.end():close])
            try:
                if name == "timing" and len(args) >= 2:
                    timings.append((int(args[0]), float(args[1])))
                elif name in ("hold", "arc") and len(args) >= 2:
                    items.append((name, int(args[0]), int(args[1])))
            except (ValueError, IndexError):
                continue
        return timings, items

    tl0, it0 = collect(text)
    tl1, it1 = collect(new)
    print("原：timing %d 条, hold/arc %d 个" % (len(tl0), len(it0)))
    print("新：timing %d 条, hold/arc %d 个" % (len(tl1), len(it1)))
    print()

    print("=== 前 20 条 timing 对照（时刻 / BPM / 拍长 60000/bpm）===")
    for i in range(min(20, len(tl0))):
        t0, b0 = tl0[i]
        t1, b1 = tl1[i]
        print("  #%-3d  原 t=%-7d bpm=%-8.2f D=%-9.2f | 新 t=%-7d bpm=%-8.2f D=%-9.2f | t'*s=%.1f %s"
              % (i, t0, b0, 60000 / abs(b0), t1, b1, 60000 / abs(b1),
                 t1 * s, "OK" if abs(t1 * s - t0) < 1.0 else "DRIFT"))

    print()
    print("=== 前 20 个 hold/arc 物量对照 ===")
    tlA = D.bpm_timeline(tl0)
    tlB = D.bpm_timeline(tl1)
    diffs = 0
    for i in range(min(20, len(it0))):
        n0, a0, b0 = it0[i]
        n1, a1, b1 = it1[i]
        bpm0 = D.bpm_at(tlA, a0)
        bpm1 = D.bpm_at(tlB, a1)
        I0 = 30000.0 / abs(bpm0) if abs(bpm0) < 255 else 60000.0 / abs(bpm0)
        I1 = 30000.0 / abs(bpm1) if abs(bpm1) < 255 else 60000.0 / abs(bpm1)
        L0 = b0 - a0
        L1 = b1 - a1
        r0 = (L0 / I0) if I0 else 0
        r1 = (L1 / I1) if I1 else 0
        c0 = 1 if L0 < I0 else int(math.ceil(r0)) - 1
        c1 = 1 if L1 < I1 else int(math.ceil(r1)) - 1
        mark = "" if c0 == c1 else "  <<< 不一致 %+d" % (c1 - c0)
        if c0 != c1:
            diffs += 1
        print("  #%-3d %-5s 原 L=%-7d I=%-8.2f L/I=%-10.5f -> %d | 新 L=%-7d I=%-8.2f L/I=%-10.5f -> %d%s"
              % (i, n0, L0, I0, r0, c0, L1, I1, r1, c1, mark))
    print()
    print("前 20 个里不一致 =", diffs)

    # 整体统计：所有物件的 ceil(L/I) 差异分布
    print()
    print("=== 全部物件：ceil(L/I) 差异分布 ===")
    import collections
    dist = collections.Counter()
    for (n0, a0, b0), (n1, a1, b1) in zip(it0, it1):
        bpm0 = D.bpm_at(D.bpm_timeline(tl0), a0)
        bpm1 = D.bpm_at(D.bpm_timeline(tl1), a1)
        if abs(bpm0) < 1e-9 or abs(bpm1) < 1e-9:
            continue
        I0 = (30000.0 if abs(bpm0) < 255 else 60000.0) / abs(bpm0)
        I1 = (30000.0 if abs(bpm1) < 255 else 60000.0) / abs(bpm1)
        L0, L1 = b0 - a0, b1 - a1
        if L0 < I0 or L1 < I1:
            continue
        c0 = int(math.ceil(L0 / I0)) - 1
        c1 = int(math.ceil(L1 / I1)) - 1
        dist[c1 - c0] += 1
    for k in sorted(dist):
        print("   差 %+d : %d 个" % (k, dist[k]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
