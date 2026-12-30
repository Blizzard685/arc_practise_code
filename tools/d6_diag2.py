# -*- coding: utf-8 -*-
"""对账诊断：arctap 到底有没有被 chart_density 数进去。"""
from __future__ import annotations

import re
import zipfile

import d5_speed as D


def matching_close(s: str, open_idx: int) -> int:
    """返回与 open_idx 处 '(' 配对的 ')' 下标；找不到返回 -1。"""
    depth = 0
    for i in range(open_idx, len(s)):
        ch = s[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    for name in ("assets/songs/arcahv/2.aff", "assets/songs/arcahv/0.aff"):
        text = z.read(name).decode("utf-8", "replace")
        n_tap = n_hold = n_arc = 0
        n_arctap = 0
        n_arctap_rfind = 0
        for raw in text.splitlines():
            s = raw.strip()
            m = D.STMT_RE.match(s)
            if not m:
                if D.BARE_RE.match(s):
                    n_tap += 1
                continue
            nm = m.group(2)
            open_idx = m.end() - 1
            close = matching_close(s, open_idx)
            if close < 0:
                continue
            if nm == "arc":
                n_arc += 1
                n_arctap += len(D.ARCTAP_RE.findall(s[close + 1:]))
            elif nm == "hold":
                n_hold += 1
            elif nm == "timing":
                pass
            # 旧口径（rfind）
            rf = s.rfind(")")
            if nm == "arc":
                n_arctap_rfind += len(D.ARCTAP_RE.findall(s[rf + 1:]))
        print("### %s" % name)
        print("  bare tap     = %d" % n_tap)
        print("  hold         = %d" % n_hold)
        print("  arc          = %d" % n_arc)
        print("  arctap(配对) = %d" % n_arctap)
        print("  arctap(rfind)= %d" % n_arctap_rfind)
        print("  chart_density= %d" % D.chart_density(text))
        print("  修正后密度   = %d"
              % (D.chart_density(text) - n_arctap_rfind + n_arctap))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
