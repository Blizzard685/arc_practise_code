# -*- coding: utf-8 -*-
"""对比官方 packlist 与我们的注入条目，找出字段差异。"""
from __future__ import annotations

import collections
import json
import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    names = [n for n in z.namelist() if n.lower().endswith("packlist")]
    print("APK 内 packlist 候选 =", names)
    data = json.loads(z.read(names[0]).decode("utf-8", "replace"))
    packs = data["packs"]
    print("官方包数 =", len(packs))
    keys = collections.Counter()
    for p in packs:
        for k in p:
            keys[k] += 1
    print("字段出现次数（共 %d 包）:" % len(packs))
    for k, v in keys.most_common():
        print("   %-28s %d" % (k, v))
    print()
    print("=== 样例：base 包 ===")
    for p in packs:
        if p.get("id") == "base":
            print(json.dumps(p, ensure_ascii=False, indent=2)[:2000])
            break
    print()
    print("=== 样例：另一个 extend 包 ===")
    for p in packs:
        if p.get("is_extend_pack") and p.get("id") != "base":
            print(json.dumps(p, ensure_ascii=False, indent=2)[:1500])
            break
    print()
    print("=== 我们的条目（注入用） ===")
    ours = {
        "id": "generated",
        "section": "arcaea",
        "plus_character": -1,
        "is_extend_pack": True,
        "name_localized": {"en": "Generated"},
        "description_localized": {"en": "Practice slices generated offline"},
    }
    print(json.dumps(ours, ensure_ascii=False, indent=2))
    print()
    # 官方是否用 name_localized 对象？section 取值？
    sec = collections.Counter(p.get("section") for p in packs)
    print("section 分布 =", dict(sec))
    pc = collections.Counter(p.get("plus_character") for p in packs)
    print("plus_character 分布 =", dict(pc))
    ext = collections.Counter(p.get("is_extend_pack") for p in packs)
    print("is_extend_pack 分布 =", dict(ext))
    nl = [p for p in packs if isinstance(p.get("name_localized"), dict)]
    print("name_localized 是对象的包数 =", len(nl), "/", len(packs))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
