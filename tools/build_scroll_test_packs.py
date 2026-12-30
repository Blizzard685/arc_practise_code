# -*- coding: utf-8 -*-
r"""给"下落流速"做**难曲对照包**（只读官方 APK，产出可直接放进 charts/ 的 zip）。

背景：2026-10-07 的 A/B 已经确认 —— 引擎的下落速率 = 该时刻 `timing.bpm` ÷ 该曲 `songlist.bpm_base`，
我们把 `bpm_base` 写死 120 时谱面"奇快"，照抄源曲基准就正常。需求方想再拿几首**更难的**验证。

做法（**故意做到最干净**）：1.00× 的"练习谱"= 官谱逐字节拷贝 + 同一条音频，
**唯一差别就是 songlist.json 里的 `bpm/bpm_base`**：
  · `… base=<源基准>`  ⇒ 应当与官谱**下落速度完全一致**；
  · `… base=120 FAST`  ⇒ 应当明显更快（对照组，用完可删）。
谱面写进 PST 槽（`0.aff` + `ratingClass:0`），与生成器口径一致；曲包用 `generated`（游戏里的 "Practice"）。

用法：
    python tools/build_scroll_test_packs.py                 # 默认三首：testify BYD / dantalion FTR / cyaegha FTR
    python tools/build_scroll_test_packs.py --out <目录>
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

APK = r"D:\arc-work\ui\arc_v2base_a8e056e8.apk"
DEFAULT_SONGS = [("testify", "BYD", 3), ("dantalion", "FTR", 2), ("cyaegha", "FTR", 2)]
OBJ_RE = re.compile(r"^(?:\w+\()?\(?\s*(\d+)")

def last_object_ms(aff: str) -> int:
    """谱面里最后一个物件的时间（ms），用来给包名里的区间收尾。"""
    best = 0
    for raw in aff.splitlines():
        s = raw.strip()
        if not s or s.startswith("//") or s.startswith("AudioOffset") or s.startswith("timing("):
            continue
        m = re.match(r"^(?:\(|hold\(|arc\(|arctap\(|flick\(|camera\(|scenecontrol\()", s)
        if not m:
            continue
        nums = re.findall(r"\d+", s.split(")")[0])
        if nums:
            best = max(best, int(nums[0]))
            if s.startswith(("hold(", "arc(")) and len(nums) > 1:
                best = max(best, int(nums[1]))
    return best


def build(out_dir: str, songs) -> int:
    if not os.path.exists(APK):
        raise SystemExit("找不到官方 APK：%s（请把路径改对）" % APK)
    os.makedirs(out_dir, exist_ok=True)
    z = zipfile.ZipFile(APK)
    official = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]
    by_id = {s.get("id"): s for s in official}
    made = []
    for src, diff, slot in songs:
        entry = by_id.get(src)
        if not entry:
            print("!! 名册里没有 %s，跳过" % src)
            continue
        aff = z.read("assets/songs/%s/%d.aff" % (src, slot))
        ogg = z.read("assets/songs/%s/base.ogg" % src)
        jpg = z.read("assets/songs/%s/1080_base.jpg" % src)
        ms = last_object_ms(aff.decode("utf-8", "replace"))
        rating = 0
        for d in entry.get("difficulties", []):
            if d.get("ratingClass") == slot:
                rating = d.get("rating", 0) or 0
        title = (entry.get("title_localized") or {}).get("en", src)
        src_bpm = entry.get("bpm", "120")
        src_base = entry.get("bpm_base", 120)
        for start, label, bpm, base in (
            (0, "base=%s" % int(src_base), src_bpm, src_base),          # 与官谱一致
            (1, "base=120 FAST", "120", 120),                            # 对照组（旧写法）
            (2, "bpm=%s base=120" % src_bpm, src_bpm, 120),              # 只把 bpm 写对
            (3, "bpm=120 base=%s" % int(src_base), "120", src_base),     # 只把 bpm_base 写对
        ):
            pkg = "%s_%s_t_%d-%d_100" % (src, diff, start, ms)
            song = {
                "id": pkg,
                "title_localized": {"en": "%s %s 1.00x %s" % (title, diff, label)},
                "artist": entry.get("artist", ""),
                "bpm": bpm,
                "bpm_base": base,
                # 练习谱归到我们自己的包（与模块的 id 形态判据、packs.json 一致）
                "set": "generated",
                "practice": True,
                "source_id": src,
                "side": 0,
                "bg": base and "base_light" or "base_light",
                "audioPreview": 0,
                "audioPreviewEnd": 15000,
                "difficulties": [{
                    "ratingClass": 0,
                    "rating": rating or 1,
                    "chartDesigner": "scroll-test",
                }],
            }
            path = os.path.join(out_dir, pkg + ".zip")
            with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as out:
                out.writestr("songlist.json",
                             json.dumps({"songs": [song]}, ensure_ascii=False, indent=1))
                out.writestr("0.aff", aff)
                out.writestr("base.ogg", ogg)
                out.writestr("base.jpg", jpg)
            made.append((pkg, os.path.getsize(path), base, len(aff), len(ogg)))
            print("%-42s size=%-9d bpm_base=%-5s aff=%dB ogg=%dB" %
                  (pkg + ".zip", os.path.getsize(path), base, len(aff), len(ogg)))
    print("\n共 %d 个包 → %s" % (len(made), out_dir))
    print("放进设备：adb push <包> /sdcard/Android/data/moe.inf.arc/files/ArcHelper/charts/ ，重启游戏")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", ".tmp", "scroll-test"))
    args = ap.parse_args()
    return build(os.path.abspath(args.out), DEFAULT_SONGS)


if __name__ == "__main__":
    raise SystemExit(main())
