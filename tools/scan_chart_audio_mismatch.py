# -*- coding: utf-8 -*-
r"""扫官方 APK：哪些谱面的**物件时间超过音频时长**（以及哪些谱面带负 BPM 演出）。

为什么：2026-10-09 发现 —— `testify [BYD]` 的谱面里有 `timing(170000,-17800000.00,4.00)` 这种
**负 BPM 演出段**，紧跟其后的 arc 时间戳到 **263539 ms**，而这条曲子的音频只有 **176630 ms**。
官方自己这么写没问题（那些物件永远判定不到），但**我们的切片器会把它当真实范围**：

  · 按物量切片：`t1 = max(选中物件的 end)` ⇒ 263539
  · 按时间切片：滑条上限就是 `lastEnd` ⇒ 263539
  ⇒ 于是我们让音频渲染器去裁 **[0, 263539]**，而源音频只有 176630 ms ——
     请求超出 87 秒的音频，是"生成成功但进曲目闪退"的**重点嫌疑**之一。

用法：
    python tools/scan_chart_audio_mismatch.py [--min-overrun 300]
输出：每首曲子一行，列出"谱面最大物件时间 / 音频时长 / 超出多少 / 是否含负 BPM"。
"""
from __future__ import annotations

import argparse
import collections
import io
import json
import os
import re
import struct
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

DEFAULT_APK = r"D:\arc-work\ui\arc_v2base_a8e056e8.apk"
TIMING = re.compile(r"timing\(\s*(-?\d+)\s*,\s*(-?[\d.]+)")
OBJ = re.compile(r"^\s*(?:\(|(hold|arc|arctap|flick|camera|scenecontrol)\()\s*(-?\d+)")


def ogg_duration_ms(data: bytes) -> float:
    """Ogg 末页 granule ÷ 44100（这个游戏的音频都是 44.1 kHz，已用 ffmpeg 交叉核对过）。"""
    offs, last_granule = [], 0
    i = 0
    while True:
        j = data.find(b"OggS", i)
        if j < 0:
            break
        offs.append(j)
        i = j + 4
    if offs and offs[-1] + 27 <= len(data):
        last_granule = struct.unpack_from("<q", data, offs[-1] + 6)[0]
    return last_granule / 44.1


def scan_chart(text: str):
    """→ (最后一处物件时间, 负 BPM 次数, 最负 BPM)。含 timinggroup 内的物件（官方演出就在里面）。"""
    header, last_obj, neg, min_bpm = True, 0, 0, 0.0
    for raw in text.split("\n"):
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            continue
        m = TIMING.match(s)
        if m:
            bpm = float(m.group(2))
            if bpm < 0:
                neg += 1
                min_bpm = min(min_bpm, bpm)
            continue
        m = OBJ.match(s)
        if m:
            last_obj = max(last_obj, int(m.group(2)))
    return last_obj, neg, min_bpm


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--apk", default=DEFAULT_APK)
    parser.add_argument("--min-overrun", type=int, default=300)
    parser.add_argument("--out", default=os.path.join("evidence", "research-speed", "谱面超出音频-官方全量.txt"))
    args = parser.parse_args()

    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read("assets/songs/songlist").decode("utf-8"))["songs"]
    names = set(z.namelist())
    rows, bad = [], []
    for s in songs:
        sid = s.get("id")
        if not sid:
            continue
        affs = sorted(n for n in names if n.startswith("assets/songs/%s/" % sid) and n.endswith(".aff"))
        ogg = "assets/songs/%s/base.ogg" % sid
        if not affs or ogg not in names:
            continue
        dur = ogg_duration_ms(z.read(ogg))
        slots = []
        for a in affs:
            slot = os.path.basename(a).split(".")[0]
            last, neg, minbpm = scan_chart(z.read(a).decode("utf-8", "replace"))
            slots.append((slot, last, neg, minbpm))
        worst = max(x[1] for x in slots)
        over = worst - dur
        if over > args.min_overrun:
            bad.append((sid, worst, dur, over, slots))
        rows.append((sid, worst, dur, over, slots))

    lines = ["# 官方谱面：物件时间 vs 音频时长（%d 首）" % len(rows), "",
             "超出 > %d ms 的（**我们的切片器会把这些时间当成真实范围**）：" % args.min_overrun, "",
             "| 曲目 | 最大物件时间 | 音频时长 | 超出 | 含负 BPM 的难度 |", "|---|---|---|---|---|"]
    bad.sort(key=lambda r: -r[3])
    for sid, worst, dur, over, slots in bad:
        negs = ", ".join("%s(%d 处, 最负 %.0f)" % (sl, n, b) for sl, _, n, b in slots if n)
        lines.append("| %s | %d ms | %.0f ms | **+%d ms** | %s |" % (sid, worst, dur, over, negs or "-"))
    lines += ["", "## 全部（按超出排序，前 40）", "", "| 曲目 | 最大物件 | 音频 | 超出 |", "|---|---|---|---|"]
    for sid, worst, dur, over, _ in sorted(rows, key=lambda r: -r[3])[:40]:
        lines.append("| %s | %d | %.0f | %+d |" % (sid, worst, dur, over))
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    io.open(args.out, "w", encoding="utf-8").write("\n".join(lines) + "\n")

    print("扫描 %d 首；超出 %d ms 的共 **%d** 首：" % (len(rows), args.min_overrun, len(bad)))
    for sid, worst, dur, over, slots in bad[:15]:
        print("  %-22s 谱面 %8d ms  音频 %7.0f ms  **+%d ms**  负BPM难度=%s"
              % (sid, worst, dur, over, [sl for sl, _, n, _ in slots if n] or "-"))
    print("\n明细写到 %s" % args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
