# -*- coding: utf-8 -*-
r"""生成"设备练习谱清理"的删除清单 + manifest（**默认 dry-run，不删任何东西**）。

判据与保留规则（写在代码里，可复跑、可反驳）：

保留（最小验证集 + 对照）：
  · `deinosphainein_FTR_t_11-164526_74.zip`  ← T1：修好组内 timing 的谱 + 拉伸音频（10-11 真机验过不崩）
  · `deinosphainein_FTR_t_12-164526_74.zip`  ← T2：我们的谱 + 官方音频（分组对照用）
  · `deinosphainein_FTR_t_13-164526_74.zip`  ← T3：修好的谱 + 官方音频（10-11 真机验过不崩）
  · `deinosphainein_FTR_t_0-164526_074.zip`  ← 会崩的基线包（对照物，修好的包要跟它比）
  · `deinosphainein.zip`、`cyaegha.zip`      ← 源曲包（**不动**；这里只列出来说明它们不参与删除）

删除（其余全部练习谱 + 已隔离的坏包 + 历史面板产物）：
  · 所有 `*_<难度>_<t|n>_*-*_*.zip` 生成物（旧口径、已被新口径取代）
  · `.zip.corrupt` 已隔离坏包（保留证据在 evidence/ 里，设备上不再需要）
  · `arcahv_2_t_0-30000_075/100.zip`（早期悬浮面板测试产物）

用法：
    python tools\plan_device_chart_cleanup.py                     # dry-run，打印清单
    python tools\plan_device_chart_cleanup.py --apply             # 真删（需要设备已连）
    python tools\plan_device_chart_cleanup.py --apply --serial 10.208.106.51:42949
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ADB = r"D:\android-sdk\platform-tools\adb.exe"
DEV_CHARTS = "/sdcard/Android/data/moe.inf.arc/files/ArcHelper/charts"

KEEP = {
    # 闪退专题的三张单变量对照 + 会崩的基线
    "deinosphainein_FTR_t_11-164526_74.zip": "T1 修好组内 timing 的谱 + 拉伸音频（10-11 真机验过：不崩）",
    "deinosphainein_FTR_t_12-164526_74.zip": "T2 我们的谱 + 官方音频（单变量对照）",
    "deinosphainein_FTR_t_13-164526_74.zip": "T3 修好的谱 + 官方音频（10-11 真机验过：不崩）",
    "deinosphainein_FTR_t_0-164526_074.zip": "会崩的基线包（修好的包与它对照）",
}

PRACTICE = re.compile(r"_(PST|PRS|FTR|BYD|ETR|INS)_([tn])_\d+-\d+_\d+", re.I)
SOURCE = re.compile(r"^[a-z0-9]+\.zip$")


def list_device(serial: str) -> list[str]:
    for _ in range(4):
        subprocess.run([ADB, "connect", serial], capture_output=True, text=True)
        r = subprocess.run([ADB, "-s", serial, "shell", f"ls {DEV_CHARTS}/"],
                           capture_output=True, text=True)
        names = [x.strip() for x in r.stdout.splitlines() if x.strip()]
        if names:
            return names
    return []


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="10.208.106.51:42949")
    ap.add_argument("--apply", action="store_true", help="真删（默认 dry-run）")
    ap.add_argument("--manifest", default=r"evidence\round8\cleanup-manifest.txt")
    args = ap.parse_args()

    names = list_device(args.serial)
    if not names:
        print("!! 拿不到设备清单（adb 掉线？）—— 中止，什么都没删")
        return 1

    keep, delete, source, unknown = [], [], [], []
    for n in names:
        if n in KEEP:
            keep.append(n)
        elif n.endswith((".zip.corrupt", ".part")):
            delete.append(n)
        elif PRACTICE.search(n):
            delete.append(n)
        elif SOURCE.match(n):
            source.append(n)
        else:
            unknown.append(n)

    print("设备 charts 总数      : %d" % len(names))
    print("源曲包（**不动**）    : %d" % len(source))
    print("保留（最小验证集）    : %d" % len(keep))
    print("删除                  : %d" % len(delete))
    print("无法归类（不删）      : %d %s" % (len(unknown), unknown if unknown else ""))
    print()
    print("保留明细：")
    for n in keep:
        print("   KEEP   %-46s %s" % (n, KEEP[n]))
    print()
    print("删除明细：")
    for n in sorted(delete):
        print("   DELETE %s" % n)

    os.makedirs(os.path.dirname(os.path.abspath(args.manifest)), exist_ok=True)
    with open(args.manifest, "w", encoding="utf-8") as f:
        f.write("# 设备练习谱清理 manifest\n")
        f.write("# 目标目录：%s\n" % DEV_CHARTS)
        f.write("# 源曲包 %d 个：不动\n\n" % len(source))
        f.write("[KEEP] 保留 %d 个\n" % len(keep))
        for n in sorted(keep):
            f.write("KEEP\t%s\t%s\n" % (n, KEEP[n]))
        f.write("\n[DELETE] 删除 %d 个\n" % len(delete))
        for n in sorted(delete):
            f.write("DELETE\t%s\n" % n)
        f.write("\n[UNTOUCHED] 源曲包 %d 个（不列出，见 device-source-packs.txt）\n" % len(source))
        if unknown:
            f.write("\n[UNKNOWN] 未归类、未删 %d 个\n" % len(unknown))
            for n in sorted(unknown):
                f.write("UNKNOWN\t%s\n" % n)
    print()
    print("=> manifest 写到 %s" % args.manifest)

    if not args.apply:
        print()
        print("（dry-run：什么都没删。加 --apply 才真删）")
        return 0

    ok = 0
    for n in sorted(delete):
        for _ in range(3):
            subprocess.run([ADB, "connect", args.serial], capture_output=True, text=True)
            r = subprocess.run([ADB, "-s", args.serial, "shell",
                                f"rm -f '{DEV_CHARTS}/{n}'"], capture_output=True, text=True)
            if r.returncode == 0:
                ok += 1
                break
    print("删除完成：%d / %d" % (ok, len(delete)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
