# -*- coding: utf-8 -*-
r"""官方全量：**每个 timinggroup 的第一个物件之前有没有 timing**（= 组的基准 BPM）。

用途（N2 的"全量筛选"）：判定"组内 timing 丢失"这件事在官方谱面里的真实形态，
顺便给生成端一条可复跑的"孤儿组"判据。

用法：python tools\scan_group_baseline.py
"""
from __future__ import annotations

import importlib.util
import json
import os
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))


def load_validator():
    spec = importlib.util.spec_from_file_location("vs", os.path.join(HERE, "validate_slice_all.py"))
    mod = importlib.util.module_from_spec(spec)
    # dataclasses 装饰器要按 __module__ 回查 sys.modules，先登记再 exec。
    sys.modules["vs"] = mod
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    apk = r"D:\arc-work\ui\arc_v2base_a8e056e8.apk"
    if len(sys.argv) > 1:
        apk = sys.argv[1]
    vs = load_validator()
    z = zipfile.ZipFile(apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]

    charts = 0
    groups = 0
    non_empty = 0
    orphan = 0
    examples = []
    for s in songs:
        for d in s.get("difficulties", []):
            rc = d.get("ratingClass")
            try:
                text = z.read("assets/songs/%s/%d.aff" % (s["id"], rc)).decode("utf-8", "replace")
            except KeyError:
                continue
            charts += 1
            for g in vs.group_base_report(text):
                groups += 1
                if not g["obj_times"]:
                    continue
                non_empty += 1
                if not any(t <= g["min_obj"] for t in g["timings"]):
                    orphan += 1
                    if len(examples) < 12:
                        examples.append((s["id"], rc, g["index"], g["min_obj"],
                                         len(g["obj_times"]), g["timings"][:3]))

    print("charts scanned      : %d" % charts)
    print("timinggroup total   : %d" % groups)
    print("groups with objects : %d" % non_empty)
    print("groups whose first object has NO timing at/before it: %d" % orphan)
    for e in examples:
        print("   %s class=%s group#%d minObj=%s objs=%d firstTimings=%s" % e)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
