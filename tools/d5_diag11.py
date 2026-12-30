# -*- coding: utf-8 -*-
"""物量对不上的第二类根因：逐物件比对（按各自谱面文件顺序的 BPM 时间线）。"""
from __future__ import annotations

import argparse
import zipfile

import d5_speed as D


def objects(text):
    """按文件顺序取出长物件与其物量（口径同 chart_density）。"""
    tl = D.bpm_timeline(D.build_bpm_timeline(text))
    factor = 1.0
    for raw in text.splitlines():
        s = raw.strip()
        if s.lower().startswith("timingpointdensityfactor"):
            factor = float(s.split(":", 1)[1].strip())
    out = []
    groups = []
    in_header = True
    for raw in text.splitlines():
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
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
        a = D.split_args(s[m.end():c])
        if len(a) < 2:
            continue
        a0, b0 = int(a[0]), int(a[1])
        bpm = D.bpm_at(tl, a0)
        den = 0 if any(groups) else D.hold_density(a0, b0, bpm, factor)
        out.append((m.group(2), a0, b0, bpm, den))
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="ember")
    ap.add_argument("--diff", default="2")
    ap.add_argument("--speed", type=float, default=0.75)
    ap.add_argument("--top", type=int, default=10)
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    name = "assets/songs/%s/%s.aff" % (args.song, args.diff)
    text = z.read(name).decode("utf-8", "replace")
    new, st = D.transform_aff(text, args.speed)
    o0 = objects(text)
    o1 = objects(new)
    print("谱面 = %s  速度 = %.2f  长物件 %d -> %d" % (name, args.speed, len(o0), len(o1)))
    # 取 BPM 时间线对比
    tl0 = D.bpm_timeline(D.build_bpm_timeline(text))
    tl1 = D.bpm_timeline(D.build_bpm_timeline(new))
    print("原 timing 点 = %d   新 timing 点 = %d" % (len(tl0), len(tl1)))
    # 缩放到同一时间轴后比对 BPM 序列
    diff_bpm = []
    for (t0, b0) in tl0:
        t1 = D.scale_event_time(t0, args.speed, D.build_timing_snap(text, args.speed))
        near = [b for (tt, b) in tl1 if tt == t1]
        want = round(b0 * args.speed, 2)
        if not near or all(abs(b - want) > 1e-9 for b in near):
            diff_bpm.append((t0, t1, b0, want, near))
    print("缩放后 BPM 不吻合的 timing 点 = %d" % len(diff_bpm))
    for d in diff_bpm[:5]:
        print("   t0=%-8d t1=%-8d bpm0=%-10.4f 期望 %-10.4f 实际 %s" % d)
    print()
    bad = 0
    for (k0, a0, b0, p0, d0), (k1, a1, b1, p1, d1) in zip(o0, o1):
        if d0 != d1:
            bad += 1
            if bad <= args.top:
                print("  %-5s 原[%d,%d] bpm=%.4f 物量=%d   ->  新[%d,%d] bpm=%.4f 物量=%d"
                      % (k0, a0, b0, p0, d0, a1, b1, p1, d1))
    print("物量不同的长物件 = %d" % bad)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
