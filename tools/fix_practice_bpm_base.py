# -*- coding: utf-8 -*-
r"""把已经生成的练习谱的 `songlist.json` 里 `bpm` / `bpm_base` 修正为**源曲的值**。

为什么要它：2026-10-07 的调研确认（见 `第六轮-流速与闪退调研结论.md`）——
引擎的音符下落速率按**每曲基准 BPM** 归一化，而我们的生成器曾把 `bpm_base` 写死成 120，
于是生成的谱下落速度被额外乘了 `源曲基准BPM ÷ 120`（cyaegha 1.5 倍、hivemind 1.9 倍……
低 BPM 的谱反而更慢）。生成器本身已经修好（之后生成的都正确），
但**已经生成的包**元数据还是 120 —— 本脚本就是把它们就地改对（谱面与音频一个字节都不动）。

安全边界：
  · 只改 `songlist.json` 里的两个字段，**不改** `.aff` / `base.ogg` / `base.jpg`；
  · 源曲取值来自**设备上的源曲包**（即官方 songlist 的原样拷贝），找不到就跳过并报告；
  · 默认 `--dry-run`（只看表格，不动文件）；要真改加 `--apply`。

用法：
    python tools/fix_practice_bpm_base.py                     # 只看表（设备）
    python tools/fix_practice_bpm_base.py --apply             # 就地改（pull→改→push）
    python tools/fix_practice_bpm_base.py --dir <本地目录> --apply
"""
from __future__ import annotations

import argparse
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ADB = r"D:\android-sdk\platform-tools\adb.exe"
DEVICE_CHARTS = "/sdcard/Android/data/moe.inf.arc/files/ArcHelper/charts"
NAME_RE = re.compile(r"^(?P<src>.+?)_(?P<diff>PST|PRS|FTR|BYD|ETR)_(?P<mode>[tn])_"
                     r"(?P<a>\d+)-(?P<b>\d+)_(?P<sp>\d+)\.zip$")


def sh(*args: str) -> str:
    p = subprocess.run(list(args), capture_output=True)
    return p.stdout.decode("utf-8", "replace")


def device_files(serial: str) -> list[str]:
    sh(ADB, "connect", serial)
    out = sh(ADB, "-s", serial, "shell", "ls %s" % DEVICE_CHARTS)
    names = []
    for line in out.splitlines():
        n = line.strip()
        if not n.endswith(".zip"):
            continue
        if NAME_RE.match(n):
            names.append(n)
    return sorted(names)


def device_source_bpm(serial: str, src: str):
    """从设备上的源曲包读 (bpm 字符串, bpm_base 数值)。"""
    path = "%s/%s.zip" % (DEVICE_CHARTS, src)
    raw = sh(ADB, "-s", serial, "shell", "unzip -p %s songlist.json" % path)
    try:
        d = json.loads(raw)
        s = d["songs"][0]
        return s.get("bpm"), s.get("bpm_base")
    except Exception:
        return None, None


def patch_zip(local_path: str, bpm, base) -> bool:
    """就地改一个本地 zip 的 songlist.json；返回是否真的改了。"""
    with zipfile.ZipFile(local_path) as z:
        items = [(i, z.read(i.filename)) for i in z.infolist()]
    sj = [i for i, _ in enumerate(items) if items[i][0].filename.endswith("songlist.json")]
    if not sj:
        return False
    idx = sj[0]
    d = json.loads(items[idx][1].decode("utf-8"))
    s = d["songs"][0]
    if s.get("bpm") == bpm and float(s.get("bpm_base") or 0) == float(base):
        return False
    s["bpm"] = bpm
    s["bpm_base"] = base
    items[idx] = (items[idx][0], json.dumps(d, ensure_ascii=False, indent=1).encode("utf-8"))
    with zipfile.ZipFile(local_path, "w", zipfile.ZIP_DEFLATED) as z:
        for info, data in items:
            z.writestr(info, data)
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="10.208.106.51:37219")
    ap.add_argument("--dir", default="", help="本地目录（不给则用设备）")
    ap.add_argument("--apply", action="store_true")
    args = ap.parse_args()

    if args.dir:
        names = sorted(n for n in os.listdir(args.dir) if NAME_RE.match(n))
        workdir = args.dir
        use_device = False
    else:
        names = device_files(args.serial)
        # ⚠️ 工作目录必须落在仓库内（`.tmp/`）：沙箱只允许写工作区，
        # 写到系统 temp 时 adb pull 会失败（真机踩过）。
        workdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".tmp", "practicefix")
        workdir = os.path.abspath(workdir)
        os.makedirs(workdir, exist_ok=True)
        use_device = True

    print("%-46s %-10s %-10s %s" % ("练习谱", "原 bpm_base", "源 bpm_base", "动作"))
    changed = 0
    for n in names:
        src = NAME_RE.match(n).group("src")
        if use_device:
            bpm, base = device_source_bpm(args.serial, src)
        else:
            bpm = base = None
            for cand in os.listdir(workdir):
                if cand == "%s.zip" % src:
                    with zipfile.ZipFile(os.path.join(workdir, cand)) as z:
                        sj = [x for x in z.namelist() if x.endswith("songlist.json")][0]
                        s = json.loads(z.read(sj).decode("utf-8"))["songs"][0]
                        bpm, base = s.get("bpm"), s.get("bpm_base")
                    break
        local = os.path.join(workdir, n)
        if use_device:
            sh(ADB, "-s", args.serial, "pull", "%s/%s" % (DEVICE_CHARTS, n), local)
        with zipfile.ZipFile(local) as z:
            sj = [x for x in z.namelist() if x.endswith("songlist.json")][0]
            cur = json.loads(z.read(sj).decode("utf-8"))["songs"][0]
        old = cur.get("bpm_base")
        if base is None:
            print("%-46s %-10s %-10s %s" % (n[:46], old, "?", "源曲包缺失 ⇒ 跳过"))
            continue
        if float(old or 0) == float(base):
            print("%-46s %-10s %-10s %s" % (n[:46], old, base, "已正确"))
            continue
        action = "改为 %s" % base
        if args.apply:
            patch_zip(local, bpm, base)
            if use_device:
                sh(ADB, "-s", args.serial, "push", local, "%s/%s" % (DEVICE_CHARTS, n))
            action += "（已写入%s）" % ("设备" if use_device else "本地")
            changed += 1
        else:
            action += "（dry-run）"
        print("%-46s %-10s %-10s %s" % (n[:46], old, base, action))

    if changed:
        print("\n共修改 %d 个包。游戏**重启后**才会重新导入（导入缓存按文件哈希判定）。" % changed)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
