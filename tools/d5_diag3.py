"""分离实验：判定物量误差来自【时间变换】还是【BPM 变换】。

三种组合算物量：
  A) 旧 timing + 旧物件时间   = 基线
  B) 新 timing + 旧物件时间
  C) 旧 timing + 新物件时间
  D) 新 timing + 新物件时间   = 完整变换

若 B 与 A 一致、C 与 A 差异大 => 时间变换的舍入是主因
若 C 与 A 一致、B 与 A 差异大 => BPM 变换的舍入是主因
"""
from __future__ import annotations

import math
import re
import zipfile

import d5_speed as D


def collect(text: str):
    timings, items = [], []
    in_header = True
    for raw in text.splitlines():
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


def density_from(timings, items, factor=1.0) -> int:
    tl = D.bpm_timeline(timings)
    total = 0
    for (_n, a, b) in items:
        total += D.hold_density(a, b, D.bpm_at(tl, a), factor)
    return total


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    s = 0.75

    for target in ("assets/songs/abstrusedilemma/0.aff",
                   "assets/songs/acheron/1.aff"):
        text = z.read(target).decode("utf-8", "replace")
        new, _ = D.transform_aff(text, s)

        t0, i0 = collect(text)
        t1, i1 = collect(new)
        print("=" * 66)
        print(target)
        print("  timing 条数 %d/%d   物件数 %d/%d" % (len(t0), len(t1), len(i0), len(i1)))

        A = density_from(t0, i0)
        B = density_from(t1, i0)   # 只换 timing
        C = density_from(t0, i1)   # 只换物件时间（时间变了但用旧 BPM，物理上无意义，仅作诊断）
        Dd = density_from(t1, i1)
        print("  A 旧timing+旧物件 = %d   (基线)" % A)
        print("  B 新timing+旧物件 = %d   (%+d)" % (B, B - A))
        print("  C 旧timing+新物件 = %d   (%+d)" % (C, C - A))
        print("  D 新timing+新物件 = %d   (%+d)  <- 完整变换" % (Dd, Dd - A))
        print()

        # 逐物件差异：完整变换下有多少物件变了
        tl0 = D.bpm_timeline(t0)
        tl1 = D.bpm_timeline(t1)
        diff_pos = diff_neg = same = 0
        worst = []
        for (n, a, b), (_n2, a2, b2) in zip(i0, i1):
            c0 = D.hold_density(a, b, D.bpm_at(tl0, a), 1.0)
            c1 = D.hold_density(a2, b2, D.bpm_at(tl1, a2), 1.0)
            if c1 == c0:
                same += 1
            elif c1 > c0:
                diff_pos += 1
            else:
                diff_neg += 1
        print("  物件级：相同 %d  变多 %d  变少 %d" % (same, diff_pos, diff_neg))

        # 看几个变少的物件细节
        shown = 0
        for (n, a, b), (_n2, a2, b2) in zip(i0, i1):
            bpm0 = D.bpm_at(tl0, a)
            bpm1 = D.bpm_at(tl1, a2)
            c0 = D.hold_density(a, b, bpm0, 1.0)
            c1 = D.hold_density(a2, b2, bpm1, 1.0)
            if c0 != c1 and shown < 6:
                I0 = (30000.0 if abs(bpm0) < 255 else 60000.0) / abs(bpm0)
                I1 = (30000.0 if abs(bpm1) < 255 else 60000.0) / abs(bpm1)
                L0, L1 = b - a, b2 - a2
                print("     %-5s 原 t=%d..%d L=%d bpm=%.4f I=%.6f L/I=%.9f -> %d"
                      % (n, a, b, L0, bpm0, I0, L0 / I0, c0))
                print("           新 t=%d..%d L=%d bpm=%.4f I=%.6f L/I=%.9f -> %d"
                      % (a2, b2, L1, bpm1, I1, L1 / I1, c1))
                print("           L'*s=%.3f (应=%d)  I'*s=%.6f (应=%.6f)"
                      % (L1 * s, L0, I1 * s, I0))
                shown += 1
        print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
