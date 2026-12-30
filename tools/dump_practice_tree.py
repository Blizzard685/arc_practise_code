# -*- coding: utf-8 -*-
r"""输出"practice 谱面"清理后的目录树（设备侧 + 仓库侧），供 Task B 交付。

用法：
    python tools\dump_practice_tree.py > evidence\round8\TaskB-Tree.md
"""
from __future__ import annotations

import io
import os
import re
import subprocess
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ADB = r"D:\android-sdk\platform-tools\adb.exe"
SERIAL = os.environ.get("ARC_SERIAL", "10.208.106.51:42949")
BASE = "/sdcard/Android/data/moe.inf.arc/files/ArcHelper"
PRACTICE = re.compile(r"_(PST|PRS|FTR|BYD|ETR|INS)_([tn])_\d+-\d+_\d+", re.I)
SOURCE = re.compile(r"^[a-z0-9]+\.zip$")

# 保留清单（与 tools/plan_device_chart_cleanup.py KEEP 一致）
KEEP = {
    "deinosphainein_FTR_t_0-164526_074.zip": "会崩的基线包（对照物）",
    "deinosphainein_FTR_t_11-164526_74.zip": "T1 修好组内 timing 的谱 + 拉伸音频",
    "deinosphainein_FTR_t_12-164526_74.zip": "T2 我们的谱 + 官方音频",
    "deinosphainein_FTR_t_13-164526_74.zip": "T3 修好的谱 + 官方音频",
}


def sh(cmd: str) -> str:
    for _ in range(4):
        subprocess.run([ADB, "connect", SERIAL], capture_output=True, text=True)
        r = subprocess.run([ADB, "-s", SERIAL, "shell", cmd], capture_output=True, text=True)
        if r.stdout.strip():
            return r.stdout
    return ""


def main() -> int:
    print("# Task B · practise 谱面清理后的目录树\n")
    print("## 1. 设备侧 `ArcHelper/` 目录结构\n")
    print("```")
    print("ArcHelper/")
    for sub in ["charts/", "logs/", "cache/"]:
        n = len([x for x in sh(f"ls {BASE}/{sub}").splitlines() if x.strip()])
        print("├── %-12s (%d 项)" % (sub, n))
    for f in ["config.json", "packs.json", "pack-tile-generated.png", "pending-deletes.txt"]:
        r = sh(f"ls -l {BASE}/{f} 2>/dev/null")
        print("├── %-12s %s" % (f, "存在" if f in r else "不存在"))
    print("```\n")

    names = [x.strip() for x in sh(f"ls {BASE}/charts/").splitlines() if x.strip()]
    src = [n for n in names if SOURCE.match(n)]
    prac = [n for n in names if PRACTICE.search(n) or n in KEEP or n.endswith((".corrupt", ".part"))]
    other = [n for n in names if n not in src and n not in prac]

    print("## 2. `charts/` 清理后逐项\n")
    print("总数 **%d** = 源曲包 **%d** + 练习谱 **%d** + 其它 **%d**\n" %
          (len(names), len(src), len(prac), len(other)))
    print("### 2.1 保留的练习谱（%d）\n" % len(prac))
    print("| 文件 | 大小 | 说明 |")
    print("|---|---:|---|")
    for n in sorted(prac):
        r = sh(f"ls -l {BASE}/charts/'{n}'")
        size = r.split()[4] if len(r.split()) > 4 else "?"
        print("| `%s` | %s B | %s |" % (n, size, KEEP.get(n, "（未在保留清单里）")))
    print()
    print("### 2.2 源曲包（%d，**一个都没删**）\n" % len(src))
    print("```")
    for i, n in enumerate(sorted(src)):
        print("charts/%s" % n, end="\n" if (i + 1) % 4 == 0 else "    ")
    print("\n```\n")
    if other:
        print("### 2.3 其它（%d，未归类、未删）\n" % len(other))
        for n in sorted(other):
            print("- `%s`" % n)
        print()
    print("## 3. 仓库侧（工程根 `D:\\vscode-Programs\\ARC`）\n")
    print("```")
    for root, dirs, files in os.walk("."):
        dirs[:] = [d for d in dirs if d not in
                   {".git", "node_modules", "build", "obj", "__pycache__", ".gradle"}]
        depth = root.count(os.sep)
        if depth > 1:
            continue
        print("%s%s/" % ("    " * depth, os.path.basename(root) or "."))
        for f in sorted(files)[:40]:
            print("%s%s" % ("    " * (depth + 1), f))
        if len(files) > 40:
            print("%s... (%d more)" % ("    " * (depth + 1), len(files) - 40))
    print("```")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
