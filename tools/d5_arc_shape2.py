# -*- coding: utf-8 -*-
"""修正 §2.3：arc 主体到底几个参数？顺带摸 skyline / 颜色分布。"""
from __future__ import annotations

import collections
import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if D.re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    nargs_hist: collections.Counter = collections.Counter()
    y_over: collections.Counter = collections.Counter()
    color_hist: collections.Counter = collections.Counter()
    hold_nargs: collections.Counter = collections.Counter()
    bare_in_group = 0
    bare_out_group = 0
    bare_total = 0
    for name in affs:
        text = z.read(name).decode("utf-8", "replace")
        in_header = True
        groups = []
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
                groups.append(1)
                continue
            if s in ("};", "}"):
                if groups:
                    groups.pop()
                continue
            m = D.STMT_RE.match(s)
            if not m:
                if D.BARE_RE.match(s):
                    bare_total += 1
                    if groups:
                        bare_in_group += 1
                    else:
                        bare_out_group += 1
                continue
            nm = m.group(2)
            c = D.stmt_close(s, m.end() - 1)
            if c < 0:
                continue
            args = D.split_args(s[m.end():c])
            if nm == "arc":
                nargs_hist[len(args)] += 1
                if len(args) >= 7:
                    try:
                        if float(args[5]) > 1.0 or float(args[6]) > 1.0:
                            y_over["y>1"] += 1
                    except ValueError:
                        y_over["y非数"] += 1
                if len(args) >= 8:
                    color_hist[args[7].strip()] += 1
            elif nm == "hold":
                hold_nargs[len(args)] += 1
    print("arc 主体参数个数分布 :", nargs_hist.most_common(8))
    print("hold 参数个数分布    :", hold_nargs.most_common(8))
    print("arc y 越界            :", y_over.most_common(5))
    print("arc 颜色(第8参)       :", color_hist.most_common(8))
    print("裸语句总数=%d  组外=%d  组内=%d" % (bare_total, bare_out_group, bare_in_group))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
