# -*- coding: utf-8 -*-
"""验证"引擎只列有曲子的包"这一假设：数一数官方 packlist 里有多少个包是有歌的。"""
from __future__ import annotations

import collections
import json
import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    packs = json.loads(z.read("assets/songs/packlist").decode("utf-8", "replace"))["packs"]
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8", "replace"))["songs"]
    by_set = collections.Counter(s.get("set") for s in songs)
    with_songs = [p["id"] for p in packs if by_set.get(p["id"], 0) > 0]
    without = [p["id"] for p in packs if by_set.get(p["id"], 0) == 0]
    print("官方包数        =", len(packs))
    print("有曲子的包数    =", len(with_songs), "  <-- 对照界面显示的 42")
    print("没曲子的包数    =", len(without))
    print("没曲子的包      =", ", ".join(without))
    print()
    print("songlist 里出现但不在 packlist 的 set =",
          [k for k in by_set if k not in {p["id"] for p in packs}])
    print()
    # 每个 section 的有歌包数
    sec = collections.Counter()
    for p in packs:
        if by_set.get(p["id"], 0) > 0:
            sec[p.get("section")] += 1
    print("有歌包的 section 分布 =", dict(sec))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
