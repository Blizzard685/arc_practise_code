# -*- coding: utf-8 -*-
"""变速输出体检：括号是否配平、arctap 是否被缩放。"""
from __future__ import annotations

import re
import zipfile

import d5_speed as D


def matching_close(s: str, open_idx: int) -> int:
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


def probe(name: str, text: str, s: float) -> None:
    out, st = D.transform_aff(text, s)
    bad_paren = 0
    arc_lines = 0
    sample = None
    for raw in out.splitlines():
        t = raw.strip()
        if t.startswith("arc("):
            arc_lines += 1
            if t.count("(") != t.count(")"):
                bad_paren += 1
                if sample is None:
                    sample = t[:200]
    # 原始谱面里有多少 arc 带 arctap
    n_arc_at = 0
    tot_at = 0
    for raw in text.splitlines():
        t = raw.strip()
        m = D.STMT_RE.match(t)
        if m and m.group(2) == "arc":
            c = matching_close(t, m.end() - 1)
            k = len(D.ARCTAP_RE.findall(t[c + 1:])) if c >= 0 else 0
            if k:
                n_arc_at += 1
                tot_at += k
    print("### %s  s=%.2f" % (name, s))
    print("  原谱 arc 带 arctap 行 = %d    arctap 总数 = %d" % (n_arc_at, tot_at))
    print("  变速后 arc 行 = %d   括号不配平行 = %d" % (arc_lines, bad_paren))
    if sample:
        print("  样例: %s" % sample)


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    for name in ("assets/songs/arcahv/2.aff",):
        text = z.read(name).decode("utf-8", "replace")
        probe(name, text, 0.75)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
