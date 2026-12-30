"""判定引擎的 BPM 查询语义（<= 还是 <），并找出 arcahv 那个 hold 的真实归属。

做法：对同一张谱，用两种语义算物量，各做一次"变速后是否守恒"的对比：
  - 若某种语义下，原谱与变速谱物量完全一致 ⇒ 该语义正确
另外直接打印那个 hold 附近的 timing 点，看它落在哪一段。
"""
from __future__ import annotations

import bisect
import math
import zipfile

import d5_speed as D


def bpm_le(tl, t):
    """<= 语义（当前实现）"""
    return D.bpm_at(tl, t)


def bpm_lt(tl, t):
    """< 语义（严格小于）"""
    if not tl:
        return 120.0
    bpm = tl[0][1]
    for (tt, bb) in tl:
        if tt < t:
            bpm = bb
        else:
            break
    return bpm


def collect(text):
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
        nm = m.group(2)
        close = line.rfind(")")
        if close <= m.end() - 1:
            continue
        args = D.split_args(line[m.end():close])
        try:
            if nm == "timing" and len(args) >= 2:
                timings.append((int(args[0]), float(args[1])))
            elif nm in ("hold", "arc") and len(args) >= 2:
                items.append((nm, int(args[0]), int(args[1])))
        except (ValueError, IndexError):
            continue
    return timings, items


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    name = "assets/songs/arcahv/0.aff"
    text = z.read(name).decode("utf-8", "replace")
    t0, i0 = collect(text)
    tl0 = D.bpm_timeline(t0)

    print("谱面 =", name)
    print("timing 条数 =", len(t0))
    print()

    # 原点附近（0..1000ms 与 92000..96000ms）的 timing 点
    print("=== timing 点（时间 < 3000ms）===")
    for (tt, bb) in t0:
        if tt < 3000:
            print("   t=%-8d bpm=%.6f" % (tt, bb))
    print()
    print("=== timing 点（92500..95500ms，围绕那个 hold）===")
    lo, hi = 92500, 95500
    for (tt, bb) in t0:
        if lo <= tt <= hi:
            print("   t=%-8d bpm=%.6f" % (tt, bb))

    print()
    print("=== 原谱用两种语义算那个 hold ===")
    a0, b0 = 92983, 95182
    L0 = b0 - a0
    for label, fn in (("<= 语义", bpm_le), ("<  语义", bpm_lt)):
        bpm = fn(tl0, a0)
        I = (30000.0 if abs(bpm) < 255 else 60000.0) / abs(bpm)
        blk = 1 if L0 < I else int(math.ceil(L0 / I)) - 1
        print("   %s  bpm=%.6f  I=%.6f  L/I=%.9f  -> 物量 %d" % (label, bpm, I, L0 / I, blk))

    print()
    print("=== 变速后（0.75）该 hold 与附近 timing ===")
    s = 0.75
    new, st = D.transform_aff(text, s)
    t1, i1 = collect(new)
    tl1 = D.bpm_timeline(t1)
    a1, b1 = None, None
    for (nm, aa, bb), (_x, aa1, bb1) in zip(i0, i1):
        if nm == "hold" and aa == a0 and bb == b0:
            a1, b1 = aa1, bb1
            break
    print("   原 t=%d..%d  ->  新 t=%s..%s" % (a0, b0, a1, b1))
    if a1 is not None:
        L1 = b1 - a1
        for label, fn in (("<= 语义", bpm_le), ("<  语义", bpm_lt)):
            bpm = fn(tl1, a1)
            I = (30000.0 if abs(bpm) < 255 else 60000.0) / abs(bpm)
            blk = 1 if L1 < I else int(math.ceil(L1 / I)) - 1
            print("   %s  bpm=%.6f  I=%.6f  L/I=%.9f  -> 物量 %d" % (label, bpm, I, L1 / I, blk))
        print()
        print("   附近 timing（新）:")
        for (tt, bb) in t1:
            if a1 - 4000 <= tt <= b1 + 4000:
                print("      t=%-8d bpm=%.6f  %s" % (tt, bb, "<-- 起点所在段" if tt <= a1 else ""))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
