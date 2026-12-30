# -*- coding: utf-8 -*-
r"""官方 `songlist` 难度字段全量体检（可复跑）。

回答的问题（都是"全量筛选证明"要用的口径）：
  ① `ratingClass` 到底有哪些取值、各多少条；
  ② **数组下标是否等于 `ratingClass`** —— 不等于的那些歌，任何"用下标当难度槽"的代码都会读错；
  ③ 每首歌的难度槽集合形态分布；
  ④ `ratingPlus` / `ratingClassAlias` 的分布；
  ⑤ `bpm` / `bpm_base` 的类型与取值（元数据那两个字段）。

用法：
    python tools\scan_official_difficulties.py
    python tools\scan_official_difficulties.py --apk <其它 APK> --out evidence\slice-full
"""
from __future__ import annotations

import argparse
import collections
import io
import json
import os
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", default=r"D:\arc-work\ui\arc_v2base_a8e056e8.apk")
    ap.add_argument("--out", default=r"evidence\slice-full")
    args = ap.parse_args()

    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]
    os.makedirs(args.out, exist_ok=True)

    rc_count = collections.Counter()
    rows = []
    anomalies = []
    slot_sets = collections.Counter()
    for s in songs:
        diffs = s.get("difficulties", [])
        rcs = [d.get("ratingClass") for d in diffs]
        slot_sets[tuple(sorted(rcs))] += 1
        if rcs != list(range(len(rcs))) or rcs != sorted(rcs):
            anomalies.append((s["id"], rcs))
        for d in diffs:
            rc_count[d.get("ratingClass")] += 1
            rows.append({
                "id": s["id"], "rc": d.get("ratingClass"), "rating": d.get("rating"),
                "plus": bool(d.get("ratingPlus")), "alias": d.get("ratingClassAlias", 0),
                "legacy11": bool(d.get("legacy11")),
                "bpm": s.get("bpm"), "bpm_base": s.get("bpm_base"),
            })

    print("官方 songlist：%d 首，%d 条难度记录" % (len(songs), len(rows)))
    print("① ratingClass 取值分布 :", dict(sorted(rc_count.items())))
    print("③ 难度槽集合形态        :", {",".join(map(str, k)): v for k, v in sorted(slot_sets.items())})
    print("④ ratingPlus=%d 条；ratingClassAlias>0 = %d 条"
          % (sum(1 for r in rows if r["plus"]), sum(1 for r in rows if r["alias"])))
    print("② **数组下标 != ratingClass 的歌：%d 首**" % len(anomalies))
    kinds = collections.Counter(tuple(b) for _, b in anomalies)
    for k, v in kinds.items():
        print("     %s ⇒ %d 首" % (",".join(map(str, k)), v))
    bpm_types = collections.Counter(type(r["bpm"]).__name__ for r in rows)
    base_types = collections.Counter(type(r["bpm_base"]).__name__ for r in rows)
    print("⑤ bpm 类型 %s；bpm_base 类型 %s" % (dict(bpm_types), dict(base_types)))

    io.open(os.path.join(args.out, "official-difficulties.tsv"), "w", encoding="utf-8").write(
        "id\tratingClass\trating\tratingPlus\tratingClassAlias\tlegacy11\tbpm\tbpm_base\n"
        + "\n".join("%s\t%s\t%s\t%d\t%s\t%d\t%s\t%s" % (r["id"], r["rc"], r["rating"],
                                                       int(r["plus"]), r["alias"],
                                                       int(r["legacy11"]), r["bpm"], r["bpm_base"])
                    for r in rows) + "\n")
    io.open(os.path.join(args.out, "official-difficulty-array-anomalies.tsv"), "w",
            encoding="utf-8").write(
        "id\tratingClasses\n" + "\n".join("%s\t%s" % (i, ",".join(map(str, b)))
                                          for i, b in anomalies) + "\n")
    print("=> 写了两份 TSV 到 %s" % args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
