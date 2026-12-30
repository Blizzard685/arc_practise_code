# -*- coding: utf-8 -*-
"""曲包可见性排查：官方 packlist / unlocks / 包相关资源。"""
from __future__ import annotations

import collections
import json
import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    names = z.namelist()
    print("=== songs/ 下的注册类文件 ===")
    for n in names:
        low = n.lower()
        if low.startswith("assets/songs/") and "/" not in n[len("assets/songs/"):]:
            print("   %-40s %d B" % (n, z.getinfo(n).file_size))
    print()
    print("=== 名字含 pack 的资源（前 40）===")
    packish = [n for n in names if "pack" in n.lower()]
    for n in sorted(packish)[:40]:
        print("   %-60s %d B" % (n, z.getinfo(n).file_size))
    print("   共 %d 个" % len(packish))
    print()

    # unlocks 结构
    for cand in ("assets/songs/unlocks",):
        if cand in names:
            raw = z.read(cand)
            print("=== %s (%d B) ===" % (cand, len(raw)))
            try:
                data = json.loads(raw.decode("utf-8", "replace"))
                if isinstance(data, dict):
                    print("   顶层键 =", list(data)[:10])
                    for k, v in list(data.items())[:6]:
                        print("   %s -> %s" % (k, json.dumps(v, ensure_ascii=False)[:200]))
                else:
                    print("   类型 =", type(data), json.dumps(data, ensure_ascii=False)[:300])
            except Exception as exc:  # noqa: BLE001
                print("   解析失败:", exc, raw[:200])
    print()

    # 官方 packlist 里的包 id 全清单
    data = json.loads(z.read("assets/songs/packlist").decode("utf-8", "replace"))
    ids = [p["id"] for p in data["packs"]]
    print("=== 官方 packlist id（%d 个）===" % len(ids))
    print("   ", ", ".join(ids))
    print()

    # songlist 里出现的 set 值
    sl = json.loads(z.read("assets/songs/songlist").decode("utf-8", "replace"))
    sets = collections.Counter(s.get("set") for s in sl["songs"])
    print("=== songlist 里 set 的分布（%d 首）===" % len(sl["songs"]))
    for k, v in sets.most_common():
        mark = "" if k in ids else "   <-- 不在 packlist 里"
        print("   %-16s %d%s" % (k, v, mark))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
