# -*- coding: utf-8 -*-
"""A7 · D5「9 档速度逐档出成品」—— 逐档各出一条**完整可练曲包**（含真 Ogg 音频）。

DoD（计划A-无需反汇编.md · A7）：9 档报告落盘；新项目需求.md §3：0.5×~0.90× 步进 0.05（9 档）。

分工（与 `tools/d5_speed_nine.py` 配合，两条独立证据）：

  · `d5_speed_nine.py` = **全量 1842 张 × 9 档**的物量/结构对账（不产音频）；
  · 本脚本          = **逐档各出一条完整成品**（走 `d6_pack.py` 的完整管线：
                      切片 → 变速 → 音频重编码 → 裸 ZIP 契约 → 自检）。

为什么逐档只出一条而不是"9 档 × 1842 张"：
  每首成品要重编码 1~4 分钟的真 Ogg Vorbis，全量 9 档 ≈ 16,578 条、几十小时与几十 GB；
  而"每档都能出成品"这件事**逐档一条就能证明**（管线与档位无关，档位只进公式）。
  这一点如实写进报告的"未做/为什么"里，不粉饰（C3）。

用法：
  python tools/d7_nine_outputs.py                       # 默认 cyaegha/FTR 前 30 秒
  python tools/d7_nine_outputs.py --song sheriruth --diff 2 --length 20000
  python tools/d7_nine_outputs.py --out D:\\arc-work\\d5\\nine
"""
from __future__ import annotations

import argparse
import json
import pathlib
import subprocess
import sys
import time

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D

SPEEDS = [0.50, 0.55, 0.60, 0.65, 0.70, 0.75, 0.80, 0.85, 0.90]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="cyaegha")
    ap.add_argument("--diff", type=int, default=2)
    ap.add_argument("--length", type=int, default=30000, help="切片长度 ms（默认 30 s）")
    ap.add_argument("--out", default=r"D:\arc-work\d5\nine")
    args = ap.parse_args()

    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    pack = pathlib.Path(__file__).resolve().parent / "d6_pack.py"

    rows = []
    t_all = time.time()
    for s in SPEEDS:
        t0 = time.time()
        cmd = [sys.executable, str(pack),
               "--song", args.song, "--diff", str(args.diff),
               "--mode", "t", "--start", "0", "--end", str(args.length),
               "--speed", "%.2f" % s, "--out", str(out)]
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                           errors="replace")
        dt = time.time() - t0
        info = None
        txt = r.stdout or ""
        # d6_pack 会把 JSON 打到 stdout，取第一个 { 到最后一个 }
        a, b = txt.find("{"), txt.rfind("}")
        if a >= 0 and b > a:
            try:
                info = json.loads(txt[a:b + 1])
            except json.JSONDecodeError:
                info = None
        ok = bool(info) and info.get("density_exact") and info.get("aff_valid")
        rows.append({
            "speed": s, "exit": r.returncode, "ok": ok, "sec": round(dt, 1),
            "zip": (info or {}).get("zip"),
            "zip_bytes": (info or {}).get("zip_bytes"),
            "audio_bytes": (info or {}).get("audio_bytes"),
            "audio_out_ms": ((info or {}).get("audio") or {}).get("out_ms"),
            "declared": (info or {}).get("declared_density"),
            "actual": (info or {}).get("actual_density"),
            "aff_lines": (info or {}).get("aff_lines"),
            "fixed_ok": (info or {}).get("fixed_ok"),
            "fixed_fail": (info or {}).get("fixed_fail"),
            "stderr_tail": (r.stderr or "")[-200:] if r.returncode else "",
        })
        flag = "OK " if ok else "FAIL"
        print("%s %.2f×  声明 %s / 实际 %s  音频 %s ms  zip %s B  用时 %.1fs"
              % (flag, s, rows[-1]["declared"], rows[-1]["actual"],
                 rows[-1]["audio_out_ms"], rows[-1]["zip_bytes"], dt), flush=True)

    ok_all = all(x["ok"] for x in rows)
    rep = out / "nine_outputs_report.json"
    rep.write_text(json.dumps({
        "song": args.song, "diff": args.diff, "length_ms": args.length,
        "speeds": SPEEDS, "all_ok": ok_all, "rows": rows,
        "total_sec": round(time.time() - t_all, 1),
        "note": "逐档各一条完整成品（走 d6_pack 全管线：切片→变速→音频重编码→裸 ZIP→自检）；"
                "全量 9 档 × 1842 张因体积/时长未做，物量对账见 evidence/d5_nine_speeds.md。",
    }, ensure_ascii=False, indent=2), encoding="utf-8")

    print()
    print("9 档成品：%d/%d 通过；报告 %s（总耗时 %.1fs）"
          % (sum(1 for x in rows if x["ok"]), len(rows), rep, time.time() - t_all))
    return 0 if ok_all else 2


if __name__ == "__main__":
    sys.exit(main())
