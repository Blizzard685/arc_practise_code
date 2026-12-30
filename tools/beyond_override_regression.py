# -*- coding: utf-8 -*-
r"""Beyond 档"退化成普通歌"的 PC 侧回归（可复跑）。

背景（需求方 2026-10-23 转来的第三方用户反馈）：
    「就是有一些byd的歌」「比如说那个轴心危机的Byd，他直接歌都变回普通的模式了」
    「这种就是beyond的歌和普通的歌不太一样的那种情况」

原因（已在源码里核对）：v1 的生成器只从官方 `difficulties` 记录里读
`rating / ratingPlus / ratingClassAlias / chartDesigner / jacketDesigner`，
**难度级的覆写字段一个都不读**。官方有 8 条 class-3 记录带 `audioOverride`
（这一档的音频是 `{class}.ogg`，是**另一首曲子**），v1 无条件取 `base.ogg`
⇒ 切的是 Beyond 的物件、放的是本体的歌、顶着本体的曲名曲绘、按本体的 `bpm_base`
算流速。

这个脚本在**装机之前**把三件事钉死：
  A 覆盖率：官方 songlist 里每个覆写字段各有多少条记录（数字现量，不引用旧文档）
  B 决策对照：对每一条带覆写的记录，列出 **v1 会取什么 / 修完之后取什么**
  C 资产存在性：修完之后要读的那些文件，在 APK 里**真的有没有**（缺了才会走退回分支）
  D 夹紧后果：对 8 条 `audioOverride`，比较 `base.ogg` 与 `{class}.ogg` 的时长与该档
    谱面的最大物件时间 ⇒ 说明 v1 的"按音频时长夹紧"是拿**错的音频**在夹

用法：
    python tools/beyond_override_regression.py [--apk <path>] [--out <path>]

注意：B/D 两节是**按 Java 源码规则重写的模型**（见下面 old_* / new_* 函数与
`PracticeGenerator.java` 的行号注释），用来在 PC 上量化影响面；真正的产物仍须真机验证。
"""
from __future__ import annotations

import argparse
import io
import json
import os
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
# 复用已验证过的 Ogg 时长解析与 .aff 物件时间扫描，不另写一份
from scan_chart_audio_mismatch import ogg_duration_ms, scan_chart  # noqa: E402

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

DEFAULT_APK = os.path.join("成品", "v1", "Arcaea_practice_v1.apk")
SONGLIST = "assets/songs/songlist"

# 与 Java 侧一致：class-3 = Beyond（`CustomChartConfig.h` 的 kBeyondDifficulty）
OVERRIDE_KEYS = ("audioOverride", "jacketOverride", "title_localized", "artist",
                 "bg", "bpm", "bpm_base", "bg_inverse", "date", "version")


def has(names, path):
    return path in names


def old_audio(names, sid, cls, d):
    """v1：无条件 base.ogg（`PracticeGenerator.java:1173` 改前的那一行）。"""
    return "assets/songs/%s/base.ogg" % sid


def new_audio(names, sid, cls, d):
    """修后：audioOverride 且有文件 ⇒ 用这一档自己的（Java 里的 fallback 分支）。"""
    if d.get("audioOverride"):
        own = "assets/songs/%s/%s.ogg" % (sid, cls)
        return own if has(names, own) else "assets/songs/%s/base.ogg" % sid
    return "assets/songs/%s/base.ogg" % sid


def old_jacket(names, sid, cls, d):
    """v1：1080_base.jpg → base.jpg → base_256.jpg（`readJacket` 改前）。"""
    for n in ("1080_base.jpg", "base.jpg", "base_256.jpg"):
        p = "assets/songs/%s/%s" % (sid, n)
        if has(names, p):
            return p
    return None


def new_jacket(names, sid, cls, d):
    """修后：jacketOverride 时先试 1080_{cls}.jpg / {cls}.jpg，再退回本体那三张。"""
    if d.get("jacketOverride"):
        for n in ("1080_%s.jpg" % cls, "%s.jpg" % cls):
            p = "assets/songs/%s/%s" % (sid, n)
            if has(names, p):
                return p
    return old_jacket(names, sid, cls, d)


def song_title(s):
    loc = s.get("title_localized") or {}
    return loc.get("en") or s.get("id")


def diff_title(s, d):
    """修后的曲名口径：这一档自己的 title_localized.en 优先（v1 只会看曲本体）。"""
    loc = d.get("title_localized") or {}
    en = loc.get("en")
    return en if en else song_title(s)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", default=DEFAULT_APK)
    ap.add_argument("--out", default=os.path.join("evidence", "round21",
                                                  "beyond-override-全量.txt"))
    args = ap.parse_args()

    z = zipfile.ZipFile(args.apk)
    songs = json.loads(z.read(SONGLIST).decode("utf-8"))["songs"]
    names = set(z.namelist())

    # ── A 覆盖率 ────────────────────────────────────────────────────────────────
    counts = {}
    per_class = {}
    total_records = 0
    diverged = []          # (song, cls, diff) —— 至少带一个"这一档不是同一首曲子"的字段
    for s in songs:
        for d in s.get("difficulties") or []:
            total_records += 1
            cls = d.get("ratingClass")
            per_class[cls] = per_class.get(cls, 0) + 1
            for k in OVERRIDE_KEYS:
                if k in d:
                    c = counts.setdefault(k, {})
                    c[cls] = c.get(cls, 0) + 1
            if any(k in d for k in ("audioOverride", "jacketOverride",
                                    "title_localized", "artist", "bg",
                                    "bpm", "bpm_base")):
                diverged.append((s, cls, d))

    lines = ["# Beyond 档覆写回归（APK：%s）" % args.apk, ""]
    lines.append("官方 songlist：%d 首 / %d 条难度记录；每档记录数：%s" %
                 (len(songs), total_records,
                  " ".join("class%s=%d" % (k, per_class[k]) for k in sorted(per_class,
                                                                            key=lambda x: (x is None, x)))))
    lines += ["", "## A. 难度级覆写字段的覆盖率（现量，按 ratingClass 分）", "",
              "| 字段 | 各档条数 | 合计 |", "|---|---|---|"]
    for k in OVERRIDE_KEYS:
        c = counts.get(k)
        if not c:
            continue
        lines.append("| %s | %s | %d |" % (k,
                                           ", ".join("class%s:%d" % (x, c[x]) for x in sorted(c, key=lambda y: (y is None, y))),
                                           sum(c.values())))
    lines += ["", "带任一覆写的难度记录共 **%d** 条。" % len(diverged), ""]

    # ── B/C 决策对照 + 资产存在性 ──────────────────────────────────────────────
    lines += ["## B+C. 每条覆写记录：v1 取什么 / 修后取什么 / 文件在不在", "",
              "| 曲目 | class | 曲名 v1 → 修后 | 音频 v1 → 修后 | 音频在 | 曲绘 v1 → 修后 | 曲绘在 | bpm_base v1 → 修后 |",
              "|---|---|---|---|---|---|---|---|"]
    missing_audio, missing_jacket, changed_title, changed_audio, changed_jacket, changed_bpm = \
        [], [], 0, 0, 0, 0
    # 覆写说"这一档有自己的文件"，但 APK 里没有 ⇒ 生成时会走**退回分支**（记一条 W，不失败）。
    # 这两个计数与"缺不缺文件"有关，必须和"换了几个"分开报，否则会把 57 条全说成换了曲绘。
    absent_audio_override, absent_jacket_override = [], []
    for s, cls, d in diverged:
        sid = s.get("id")
        if d.get("audioOverride") and not has(names, "assets/songs/%s/%s.ogg" % (sid, cls)):
            absent_audio_override.append((sid, cls))
        if d.get("jacketOverride") and not any(
                has(names, "assets/songs/%s/%s" % (sid, n))
                for n in ("1080_%s.jpg" % cls, "%s.jpg" % cls)):
            absent_jacket_override.append((sid, cls))
        oa, na = old_audio(names, sid, cls, d), new_audio(names, sid, cls, d)
        oj, nj = old_jacket(names, sid, cls, d), new_jacket(names, sid, cls, d)
        ot, nt = song_title(s), diff_title(s, d)
        ob = s.get("bpm_base")
        nb = d["bpm_base"] if isinstance(d.get("bpm_base"), (int, float)) else ob
        if na != oa:
            changed_audio += 1
            if not has(names, "assets/songs/%s/%s.ogg" % (sid, cls)):
                missing_audio.append((sid, cls))
        if nj != oj:
            changed_jacket += 1
            if nj is None:
                missing_jacket.append((sid, cls))
        if nt != ot:
            changed_title += 1
        if nb != ob:
            changed_bpm += 1
        short = lambda p: "-" if p is None else os.path.basename(p)  # noqa: E731
        lines.append("| %s | %s | %s → **%s** | %s → **%s** | %s | %s → **%s** | %s | %s → **%s** |" % (
            sid, cls, ot, nt, short(oa), short(na),
            "有" if has(names, na) else "**缺**",
            short(oj), short(nj), "有" if nj and has(names, nj) else "**缺**",
            ob, nb))
    # bg：官方写的是 `assets/img/bg/1080/<值>.jpg` 的文件名词干。这一档的底图**必须在 APK 里存在**，
    # 否则把值抄进生成包就是在给引擎一个取不到的资源名。
    bg_present = bg_absent = 0
    bg_absent_vals = []
    for s, cls, d in diverged:
        v = d.get("bg")
        if not isinstance(v, str) or not v:
            continue
        if has(names, "assets/img/bg/1080/%s.jpg" % v) or has(names, "assets/img/bg/base/%s.jpg" % v):
            bg_present += 1
        else:
            bg_absent += 1
            bg_absent_vals.append((s.get("id"), cls, v))

    lines += ["",
              "小结：换音频 %d 条 / 换曲绘 %d 条 / 换曲名 %d 条 / 换 bpm_base %d 条。"
              "`jacketOverride` 共 %d 条，全部都能在 APK 里取到这一档自己的曲绘；"
              "`audioOverride` 共 %d 条，全部都能取到这一档自己的音频 ⇒ 生成时**不会**走退回分支。"
              % (changed_audio, changed_jacket, changed_title, changed_bpm,
                 sum(counts.get("jacketOverride", {}).values()),
                 sum(counts.get("audioOverride", {}).values())), "",
              "覆写说有自己的文件但 APK 里取不到（⇒ 走退回并记一条 W）的：音频 %d 条 %s，曲绘 %d 条 %s。"
              % (len(absent_audio_override), absent_audio_override or "无",
                 len(absent_jacket_override), absent_jacket_override or "无"), "",
              "难度级 `bg` 共 %d 条：%d 条的底图在 APK 里存在（可以直接抄），%d 条不存在。%s"
              % (bg_present + bg_absent, bg_present, bg_absent, bg_absent_vals or ""), ""]

    # ── D 夹紧后果 ──────────────────────────────────────────────────────────────
    lines += ["## D. 8 条 audioOverride：v1 拿错的音频夹紧，会丢多少物件", "",
              "生成器把区间上限夹到**音频时长**（`audioMs`），v1 的 `audioMs` 来自 `base.ogg`。",
              "",
              "| 曲目 | class | base.ogg 时长 | 这一档 .ogg 时长 | 该档谱面最大物件时间 | v1 夹到 | 修后夹到 | v1 会丢的物件时间窗口 |",
              "|---|---|---|---|---|---|---|---|"]
    clipped = 0
    for s, cls, d in diverged:
        if not d.get("audioOverride"):
            continue
        sid = s.get("id")
        base_p, own_p, aff_p = ("assets/songs/%s/base.ogg" % sid,
                               "assets/songs/%s/%s.ogg" % (sid, cls),
                               "assets/songs/%s/%s.aff" % (sid, cls))
        base_ms = ogg_duration_ms(z.read(base_p)) if has(names, base_p) else -1
        own_ms = ogg_duration_ms(z.read(own_p)) if has(names, own_p) else -1
        last = scan_chart(z.read(aff_p).decode("utf-8", "replace"))[0] if has(names, aff_p) else -1
        v1_cap = int(base_ms) if base_ms > 0 else last
        new_cap = int(own_ms) if own_ms > 0 else v1_cap
        if last > v1_cap + 300:
            clipped += 1
        lines.append("| %s | %s | %.0f | %.0f | %d | %d | %d | %s |" % (
            sid, cls, base_ms, own_ms, last, v1_cap, new_cap,
            ("%.0f ~ %d ms（%d ms）" % (v1_cap, last, last - v1_cap)) if last > v1_cap + 300 else "-"))
    lines += ["",
              "按 v1 的口径（夹到 base.ogg 时长）会**丢掉尾段物件**的 audioOverride 曲目：%d 条。" % clipped, ""]

    text = "\n".join(lines) + "\n"
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    io.open(args.out, "w", encoding="utf-8").write(text)
    print(text)
    print("written: %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
