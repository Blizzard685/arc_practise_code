# -*- coding: utf-8 -*-
"""检查设备上的 import-report.json / manifest.json，确认切片包与曲包定义落地。"""
from __future__ import annotations

import collections
import json
import pathlib

EV = pathlib.Path(r"D:\vscode-Programs\ARC\evidence")


def main() -> int:
    rep = json.loads((EV / "d6_import_report2.json").read_text(encoding="utf-8"))
    print("report 顶层键 =", list(rep))
    entries = rep.get("entries")
    if isinstance(entries, dict):
        entries = list(entries.values())
    if not isinstance(entries, list):
        print("entries 形状不认识:", type(entries))
        return 1
    print("条目数 =", len(entries))
    if entries:
        print("首条样例 =", json.dumps(entries[0], ensure_ascii=False)[:300])
    status = collections.Counter()
    for e in entries:
        if isinstance(e, dict):
            status[e.get("status", "?")] += 1
    print("状态分布 =", dict(status.most_common(10)))
    gen = [e for e in entries
           if isinstance(e, dict) and "arcahv_2_" in json.dumps(e, ensure_ascii=False)]
    print("切片相关条目 =", len(gen))
    for e in gen[:8]:
        print("  ", json.dumps(e, ensure_ascii=False)[:200])
    pack = [e for e in entries
            if isinstance(e, dict) and "PACK" in str(e.get("status", "")).upper()]
    print("曲包相关条目 =", len(pack))
    for e in pack[:8]:
        print("  ", json.dumps(e, ensure_ascii=False)[:200])

    man = json.loads((EV / "d6_manifest2.json").read_text(encoding="utf-8"))
    print()
    print("manifest 顶层键 =", list(man) if isinstance(man, dict) else type(man))
    if isinstance(man, dict):
        for k, v in man.items():
            print("   %s = %s" % (k, (len(v) if isinstance(v, (list, dict)) else v)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
