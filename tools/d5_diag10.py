# -*- coding: utf-8 -*-
"""物量对不上的根因定位：把每个长物件的目标/实际摊开看。"""
from __future__ import annotations

import argparse
import zipfile

import d5_speed as D


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="blazingair")
    ap.add_argument("--diff", default="2")
    ap.add_argument("--speed", type=float, default=0.75)
    ap.add_argument("--top", type=int, default=8)
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    name = "assets/songs/%s/%s.aff" % (args.song, args.diff)
    text = z.read(name).decode("utf-8", "replace")
    s = args.speed

    snap = D.build_timing_snap(text, s)
    tl_orig = D.build_bpm_timeline(text)
    tl_new = sorted((D.scale_event_time(t, s, snap), round(b * s, 2))
                    for (t, b) in tl_orig)
    factor = 1.0
    for raw in text.splitlines():
        t = raw.strip()
        if t.lower().startswith("timingpointdensityfactor"):
            factor = float(t.split(":", 1)[1].strip())

    fails = []
    n_obj = 0
    for raw in text.splitlines():
        t = raw.strip()
        m = D.STMT_RE.match(t)
        if not m:
            continue
        nm = m.group(2)
        if nm not in ("hold", "arc"):
            continue
        c = D.stmt_close(t, m.end() - 1)
        if c < 0:
            continue
        a = D.split_args(t[m.end():c])
        if len(a) < 2:
            continue
        a0, b0 = int(a[0]), int(a[1])
        n_obj += 1
        a1 = D.scale_event_time(a0, s, snap)
        len1 = int(round((b0 - a0) / s))
        bpm0 = D._bpm_lookup(tl_orig, a0, snap)
        beat0 = 60000.0 / abs(bpm0) if abs(bpm0) > 1e-9 else 0.0
        target = D._blocks(b0 - a0, beat0, factor, bpm0)
        bpm1 = D._bpm_lookup(tl_new, a1, snap)
        beat1 = 60000.0 / abs(bpm1) if abs(bpm1) > 1e-9 else 0.0
        L, ok = D.fix_length(len1, beat1, factor, target, bpm1)
        if not ok:
            got = D._blocks(L, beat1, factor, bpm1)
            fails.append((nm, a0, b0, b0 - a0, bpm0, target,
                          a1, len1, bpm1, got, L))

    print("谱面 = %s   速度 = %.2f   DensityFactor = %s" % (name, s, factor))
    print("长物件 = %d   校正失败 = %d" % (n_obj, len(fails)))
    print()
    print("%-5s %-16s %-9s %-12s %-6s %-7s %-12s %-6s %-6s"
          % ("kind", "原[a0,b0]", "L0", "bpm0", "目标", "→a1", "len1", "bpm1", "实得"))
    for f in fails[: args.top]:
        (nm, a0, b0, L0, bpm0, target, a1, len1, bpm1, got, L) = f
        print("%-5s %-16s %-9d %-12.4f %-6d %-7d %-12d %-6.4f %-6d  (选 L=%d)"
              % (nm, "%d,%d" % (a0, b0), L0, bpm0, target, a1, len1, bpm1, got, L))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
