# -*- coding: utf-8 -*-
"""A7 · D5「9 档速度逐档出成品」的**全量逐档对账**。

DoD（计划A-无需反汇编.md · A7）：9 档报告落盘。
档位口径（新项目需求.md / 多D计划.md G5-1）：0.50 ~ 0.90，步进 0.05，共 9 档。

与 d5_report.py 的关系：
  · d5_report.py 跑 0.50 / 0.75 / 0.90 三档，写 D5-物量对账报告.md；
  · 本脚本跑**全部 9 档**，逐档输出同样的归因表（A/B/C 三类），
    写 evidence/d5_nine_speeds.md。
  · **不改 d5_report.py**（它的报告是对外口径，保持稳定）。

用法：
  python tools/d5_speed_nine.py                 # 全量 9 档（可能几十分钟）
  python tools/d5_speed_nine.py --limit 100     # 只跑前 100 张（手感/计时用）
  python tools/d5_speed_nine.py --speed 0.55    # 只跑某一档
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import time
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_report as R
import d5_speed as D

SPEEDS_9 = [0.50, 0.55, 0.60, 0.65, 0.70, 0.75, 0.80, 0.85, 0.90]
OUT = pathlib.Path(__file__).resolve().parent.parent / "evidence" / "d5_nine_speeds.md"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--limit", type=int, default=0, help="只跑前 N 张（0=全部）")
    ap.add_argument("--speed", type=float, default=0.0, help="只跑某一档")
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if D.re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    if args.limit:
        affs = affs[: args.limit]
    speeds = [args.speed] if args.speed else SPEEDS_9

    lines: list[str] = []
    lines.append("# D5 · 9 档速度逐档全量对账报告（A7）")
    lines.append("")
    lines.append("> 档位：0.50 / 0.55 / 0.60 / 0.65 / 0.70 / 0.75 / 0.80 / 0.85 / 0.90"
                 "（新项目需求.md；多D计划.md G5-1）")
    lines.append("> 口径：`游戏知识.md` §8；边界读法见 `d5_speed.py::_blocks`。")
    lines.append("> 数据来源：宿主 APK 内 %d 张官方谱面；脚本 `tools/d5_speed_nine.py`。" % len(affs))
    lines.append("> 归因：逐物件比对「原谱」与「变速谱」两条独立解析路径"
                 "（A 类 = 跨 255 阈值；B 类 = I'<1ms；C 类 = 无法归因 = 实现缺陷）。")
    lines.append("> **生成时间**：%s" % time.strftime("%Y-%m-%d %H:%M:%S"))
    lines.append("")
    t_all = time.time()

    summary_rows = []
    for speed in speeds:
        t0 = time.time()
        bad = []
        broken = 0
        arctap_shifted = arctap_extended = arctap_forced = 0
        fixed_fail_charts = 0
        for i, name in enumerate(affs, 1):
            text = z.read(name).decode("utf-8", "replace")
            before = D.chart_density(text)
            new, st = D.transform_aff(text, speed)
            arctap_shifted += st.arctap_shifted
            arctap_extended += st.arctap_extended
            arctap_forced += st.arctap_forced
            after = D.chart_density(new)
            probs = D.validate_aff(new)
            if len(new.splitlines()) != len(text.splitlines()):
                probs = ["行数 %d -> %d" % (len(text.splitlines()), len(new.splitlines()))] + probs
            if probs:
                broken += 1
            if st.fixed_fail:
                fixed_fail_charts += 1
            o0 = R.object_densities(text)
            o1 = R.object_densities(new)
            if len(o0) != len(o1):
                broken += 1
                continue
            d = {"A": 0, "B": 0, "C": 0}
            n = {"A": 0, "B": 0, "C": 0}
            for p0, p1 in zip(o0, o1):
                delta = p1[4] - p0[4]
                if delta == 0:
                    continue
                cls = R.classify_pair(p0, p1, speed)
                d[cls] += delta
                n[cls] += 1
            if before != after:
                bad.append((name, before, after, st.fixed_fail, d, n))
            if args.limit and i % 50 == 0:
                print("  ...%d/%d" % (i, len(affs)), flush=True)

        a_charts = sum(1 for x in bad if x[5]["A"])
        b_charts = sum(1 for x in bad if x[5]["B"])
        c_charts = sum(1 for x in bad if x[5]["C"])
        c_objects = sum(x[5]["C"] for x in bad)
        c_delta = sum(x[4]["C"] for x in bad)
        dt = time.time() - t0
        summary_rows.append((speed, len(bad), broken, c_charts, c_objects, c_delta, dt))

        lines.append("## 速度 %.2f" % speed)
        lines.append("")
        lines.append("| 项 | 值 |")
        lines.append("|---|---|")
        lines.append("| 谱面总数 | %d |" % len(affs))
        lines.append("| 结构不合法（含丢行） | **%d** |" % broken)
        lines.append("| 物量不一致的谱 | **%d** |" % len(bad))
        lines.append("| 含 A 类物件（跨 255 阈值）的谱 | %d |" % a_charts)
        lines.append("| 含 B 类物件（I'<1ms）的谱 | %d |" % b_charts)
        lines.append("| **含 C 类物件（无法归因 = 实现缺陷）的谱** | **%d** |" % c_charts)
        lines.append("| **C 类物件数 / 物量偏差** | **%d / %+d** |" % (c_objects, c_delta))
        lines.append("| 有物件没凑出目标块数的谱（校正失败） | %d |" % fixed_fail_charts)
        lines.append("| 弧尾处理（平移保块数 / 延长保块数 / 被迫延长） | %d / %d / %d |"
                     % (arctap_shifted, arctap_extended, arctap_forced))
        lines.append("| 本档耗时 | %.1f s |" % dt)
        lines.append("")
        if bad:
            lines.append("| 谱面 | 原物量 | 新物量 | 差 | A 类偏差 | B 类偏差 | C 类偏差 | 校正失败 |")
            lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
            for (nm, b, a, ff, d, _n) in bad[:40]:
                short = nm.split("/")[-2] + "/" + nm.split("/")[-1]
                lines.append("| %s | %d | %d | %+d | %+d | %+d | %+d | %d |"
                             % (short, b, a, a - b, d["A"], d["B"], d["C"], ff))
            if len(bad) > 40:
                lines.append("| …共 %d 张，其余省略 | | | | | | | |" % len(bad))
            lines.append("")
        print("速度 %.2f: 不一致 %d  结构问题 %d  C 类物件 %d (偏差 %+d)  耗时 %.1f s"
              % (speed, len(bad), broken, c_objects, c_delta, dt), flush=True)

    lines.append("## 汇总（9 档）")
    lines.append("")
    lines.append("| 速度 | 物量不一致的谱 | 结构不合法 | 含 C 类的谱 | C 类物件 | C 类偏差 | 耗时 s |")
    lines.append("|---|---:|---:|---:|---:|---:|---:|")
    for (s, nb, br, cc, co, cd, dt) in summary_rows:
        lines.append("| %.2f | %d | %d | %d | %d | %+d | %.1f |"
                     % (s, nb, br, cc, co, cd, dt))
    lines.append("")
    total_c = sum(x[4] for x in summary_rows)
    total_broken = sum(x[2] for x in summary_rows)
    lines.append("**结论**：9 档全部跑通 —— 结构不合法合计 **%d**，"
                 "C 类（无法归因的实现缺陷）物件合计 **%d**。" % (total_broken, total_c))
    lines.append("")
    lines.append("> A / B 两类偏差的成因见 `D5D6-实测记录.md` §2.2：A 类是引擎块间隔规则"
                 "在 |BPM| 跨 255 时由四分块变八分块（规则本身），B 类是 `|BPM|` 极大时"
                 "块间隔 < 1ms、整数毫秒表达不出目标块数。两者都不是实现缺陷。")
    lines.append("")

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("写出 %s（总耗时 %.1f s）" % (OUT, time.time() - t_all))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
