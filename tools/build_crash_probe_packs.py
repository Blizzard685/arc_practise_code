# -*- coding: utf-8 -*-
r"""诊断用：用 Python 造"同一张谱面、两种切割方式"的对照包，外加"换音频"的对照包。

背景（2026-10-09）：用户实测 —— 官谱孪生包（1.00×、未切片）**不崩**，我们切+变速的包**必崩**
（tombstone：GL 线程里遍历 `vector<T*>` 撞到 NULL 元素）；把已崩包的 `bpm/bpm_base` 改回 120 **也崩**
⇒ 与元数据无关，问题在**我们的切片/变速产物**。

相关性最强的线索：**崩掉的曲子都用 `timinggroup`（+ `scenecontrol`），没崩的都不用**。
而我们的切割器对 timinggroup 的处理是：**组内的 hold/arc/tap 全部丢**（`buildInventory` 直接跳过组内），
组结构原样保留 ⇒ 产物里出现"有壳没内容"的组。

本脚本产出三样（都只改 **一个** 变量）：
  T1  fix_chart ：**同一份已拉伸音频** + Python 重切的谱面（组内对象也正确缩放/平移）
  T2  orig_audio：**我们切的谱面** + **官方原始音频**（不拉伸）
  T3  fix_both  ：Python 重切谱面 + 官方原始音频

用法（在仓库根执行）：
    python tools/build_crash_probe_packs.py --song deinosphainein --slot 2 --speed 0.74 --range 0-164526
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
STMT = re.compile(r"^\s*(\w+)\s*\(")
ARCTAP = re.compile(r"arctap\s*\(\s*(-?\d+)\s*\)")
HDR = re.compile(r"^(AudioOffset|TimingPointDensityFactor)\s*:", re.I)


def scale_time(t: float, s: float) -> int:
    return int(round(t / s))


def transform(text: str, s: float) -> str:
    """把整张谱面（**含 timinggroup 内部**）按 t'=t/s、bpm'=bpm*s 变换。"""
    out = []
    header = True
    for raw in text.split("\n"):
        st = raw.strip()
        if header:
            out.append(raw)
            if st == "-":
                header = False
            continue
        if not st or st.startswith("//") or st.startswith("timinggroup") or st in ("}", "};"):
            out.append(raw)
            continue
        m = STMT.match(st)
        if m:
            name = m.group(1)
            depth, close = 0, -1
            for i in range(m.end() - 1, len(st)):
                if st[i] == "(":
                    depth += 1
                elif st[i] == ")":
                    depth -= 1
                    if depth == 0:
                        close = i
                        break
            if close < 0:
                out.append(raw)
                continue
            args = [a.strip() for a in st[m.end():close].split(",")]
            tail = st[close + 1:]
            if name == "timing" and len(args) >= 2:
                args[0] = str(scale_time(float(args[0]), s))
                args[1] = "%.2f" % (float(args[1]) * s)
            elif name in ("hold", "arc") and len(args) >= 2:
                args[0] = str(scale_time(float(args[0]), s))
                args[1] = str(scale_time(float(args[1]), s))
                if "[" in tail and "]" in tail:
                    seg = tail[tail.index("[") + 1:tail.rindex("]")]
                    kept = ["arctap(%d)" % scale_time(float(t), s) for t in ARCTAP.findall(seg)]
                    tail = ("[" + ",".join(kept) + "]" if kept else "") + tail[tail.rindex("]") + 1:]
            elif name in ("scenecontrol", "camera") and args:
                args[0] = str(scale_time(float(args[0]), s))
            out.append("%s(%s)%s" % (name, ",".join(args), tail))
            continue
        if st.startswith("("):
            close = st.find(")")
            inner = [x.strip() for x in st[1:close].split(",")]
            inner[0] = str(scale_time(float(inner[0]), s))
            out.append("(%s)%s" % (",".join(inner), st[close + 1:]))
            continue
        out.append(raw)
    return "\n".join(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", required=True)
    ap.add_argument("--slot", type=int, required=True)
    ap.add_argument("--speed", type=float, required=True)
    ap.add_argument("--range", default="", help="切片区间 start-end（ms）；不给则整曲")
    ap.add_argument("--source-zip", default="", help="已崩的产物 zip（用来取它那份已拉伸音频）")
    ap.add_argument("--out", default=".tmp/crash-probe")
    args = ap.parse_args()

    t0, t1 = (0, 0)
    if args.range:
        a, b = args.range.split("-")
        t0, t1 = int(a), int(b)

    apk = zipfile.ZipFile(APK)
    official = apk.read("assets/songs/%s/%d.aff" % (args.song, args.slot)).decode("utf-8", "replace")
    orig_ogg = apk.read("assets/songs/%s/base.ogg" % args.song)

    fixed = transform(official, args.speed)
    os.makedirs(args.out, exist_ok=True)
    src = zipfile.ZipFile(args.source_zip) if args.source_zip else None
    stretched_ogg = None
    if src:
        stretched_ogg = src.read("base.ogg")
        sj = json.loads(src.read("songlist.json").decode("utf-8"))["songs"][0]
        base_song = dict(sj)
    else:
        base_song = {"bpm": "190", "bpm_base": 190, "artist": ""}

    def write(name: str, chart: str, ogg: bytes, note: str, start: int) -> None:
        song = dict(base_song)
        song["id"] = name
        song["title_localized"] = {"en": "%s 0.74x %s" % (args.song.upper(), note)}
        song["set"] = "generated"
        song["practice"] = True
        song["source_id"] = args.song
        song["difficulties"] = [{"ratingClass": 0, "rating": 10, "chartDesigner": "crash-probe"}]
        path = os.path.join(args.out, name + ".zip")
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("songlist.json", json.dumps({"songs": [song]}, ensure_ascii=False, indent=1))
            z.writestr("0.aff", chart.encode("utf-8"))
            z.writestr("base.ogg", ogg)
            z.writestr("base.jpg", apk.read("assets/songs/%s/1080_base.jpg" % args.song))
        print("  %-52s %d 字节  [%s]" % (name + ".zip", os.path.getsize(path), note))

    print("产出对照包（%s slot=%d speed=%.2f range=%s）:" % (args.song, args.slot, args.speed, args.range or "整曲"))
    # ⚠️ 包名必须符合模块的"生成物 id 形态" `<名字>_<难度>_<t|n>_<起>-<止>_<倍率×100>`，
    #    否则会被归到隐藏的 source 包、在游戏里根本看不到。这里用不同的"起"来区分 T1/T2/T3。
    sp = int(round(args.speed * 100))
    if stretched_ogg is not None:
        write("%s_FTR_t_11-%d_%d" % (args.song, t1 or 164526, sp),
              fixed, stretched_ogg, "T1 fixed-chart + stretched-audio", t0)
    write("%s_FTR_t_12-%d_%d" % (args.song, t1 or 164526, sp),
          src.read([n for n in src.namelist() if n.endswith(".aff")][0]).decode("utf-8", "replace") if src else fixed,
          orig_ogg, "T2 our-chart + ORIGINAL audio", t0)
    write("%s_FTR_t_13-%d_%d" % (args.song, t1 or 164526, sp),
          fixed, orig_ogg, "T3 fixed-chart + original audio", t0)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
