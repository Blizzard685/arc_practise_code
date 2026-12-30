# -*- coding: utf-8 -*-
"""D5 物量对账报告：逐物件归因，产出可复核的结论。

归因口径（逐物件比对原谱 / 变速谱，两条路径独立解析）：
  A 类 · 跨 255 阈值：物件起点 |BPM| >= 255 而 |BPM×s| < 255。
      → 引擎块间隔规则由四分块（60000/BPM）变八分块（30000/BPM），
        物量**按规则本身**约翻倍，与实现无关。
  B 类 · 极限 BPM：变换后块间隔 I' < 1ms，整数毫秒无法表达目标块数。
  C 类 · 其它：A/B 都不沾却仍然变化 —— **视为实现缺陷，必须为 0**。

判定：
  · 结构不合法（含丢行）= 0
  · C 类物件数 = 0
  · 剩余不一致谱面全部由 A/B 两类解释

输出：`D5-物量对账报告.md`
"""
from __future__ import annotations

import pathlib
import zipfile

import d5_speed as D

SPEEDS = (0.5, 0.75, 0.9)


def object_densities(text: str):
    """按文件顺序返回长物件 (kind, a, b, bpm, den)；noinput 组内的记 den=0。"""
    tl = D.bpm_timeline(D.build_bpm_timeline(text))
    factor = 1.0
    for raw in text.splitlines():
        s = raw.strip()
        if s.lower().startswith("timingpointdensityfactor"):
            try:
                factor = float(s.split(":", 1)[1].strip())
            except Exception:
                pass
    out = []
    groups: list[bool] = []
    in_header = True
    for raw in text.splitlines():
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            m0 = D.STMT_RE.match(s)
            inner = ""
            if m0:
                c0 = D.stmt_close(s, m0.end() - 1)
                if c0 > m0.end() - 1:
                    inner = s[m0.end():c0]
            groups.append("noinput" in [a.strip() for a in D.split_args(inner)])
            continue
        if s in ("};", "}"):
            if groups:
                groups.pop()
            continue
        m = D.STMT_RE.match(s)
        if not m or m.group(2) not in ("hold", "arc"):
            continue
        c = D.stmt_close(s, m.end() - 1)
        if c < 0:
            continue
        args = D.split_args(s[m.end():c])
        if len(args) < 2:
            continue
        try:
            a0, b0 = int(args[0]), int(args[1])
        except ValueError:
            continue
        bpm = D.bpm_at(tl, a0)
        den = 0 if any(groups) else D.hold_density(a0, b0, bpm, factor)
        out.append((m.group(2), a0, b0, bpm, den))
    return out


def interval_of(bpm: float, factor: float) -> float:
    b = abs(bpm)
    if b <= 0:
        return 0.0
    return ((30000.0 / b) if b < 255.0 else (60000.0 / b)) / (factor or 1.0)


def classify_pair(o0, o1, speed: float) -> str:
    (_k0, _a0, _b0, bpm0, _d0) = o0
    (_k1, _a1, _b1, bpm1, _d1) = o1
    if abs(bpm0) >= 255.0 > abs(bpm1):
        return "A"
    iv = interval_of(bpm1, 1.0)
    if 0 < iv < 1.0:
        return "B"
    return "C"


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if D.re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    lines: list[str] = []
    lines.append("# D5 · 变速物量对账报告")
    lines.append("")
    lines.append("> 口径：`游戏知识.md` §8；边界读法见 `d5_speed.py::_blocks` 的说明。")
    lines.append("> 数据来源：宿主 APK 内全部 %d 张官方谱面；脚本 `tools/d5_report.py`。" % len(affs))
    lines.append("> 归因：逐物件比对「原谱」与「变速谱」两条独立解析路径。")
    lines.append("")

    for speed in SPEEDS:
        bad = []
        broken = 0
        sum_speed = 0
        for i, name in enumerate(affs, 1):
            text = z.read(name).decode("utf-8", "replace")
            before = D.chart_density(text)
            new, st = D.transform_aff(text, speed)
            after = D.chart_density(new)
            probs = D.validate_aff(new)
            if len(new.splitlines()) != len(text.splitlines()):
                probs = ["行数 %d -> %d" % (len(text.splitlines()), len(new.splitlines()))] + probs
            if probs:
                broken += 1
            o0 = object_densities(text)
            o1 = object_densities(new)
            if len(o0) != len(o1):
                broken += 1
                continue
            d = {"A": 0, "B": 0, "C": 0}
            n = {"A": 0, "B": 0, "C": 0}
            for p0, p1 in zip(o0, o1):
                delta = p1[4] - p0[4]
                if delta == 0:
                    continue
                cls = classify_pair(p0, p1, speed)
                d[cls] += delta
                n[cls] += 1
            if before != after:
                bad.append((name, before, after, st.fixed_fail, d, n))
        a_charts = sum(1 for x in bad if x[5]["A"])
        b_charts = sum(1 for x in bad if x[5]["B"])
        c_charts = sum(1 for x in bad if x[5]["C"])
        c_objects = sum(x[5]["C"] for x in bad)
        c_delta = sum(x[4]["C"] for x in bad)
        sum_speed += 1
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
        lines.append("")
        if bad:
            lines.append("| 谱面 | 原物量 | 新物量 | 差 | A 类偏差 | B 类偏差 | C 类偏差 | 校正失败 |")
            lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
            for (nm, b, a, ff, d, _n) in bad[:30]:
                short = nm.split("/")[-2] + "/" + nm.split("/")[-1]
                lines.append("| %s | %d | %d | %+d | %+d | %+d | %+d | %d |"
                             % (short, b, a, a - b, d["A"], d["B"], d["C"], ff))
            if len(bad) > 30:
                lines.append("| …共 %d 张，其余省略 | | | | | | | |" % len(bad))
            lines.append("")
        print("速度 %.2f: 不一致 %d  结构问题 %d  C 类物件 %d (偏差 %+d)"
              % (speed, len(bad), broken, c_objects, c_delta), flush=True)

    out = pathlib.Path(__file__).resolve().parent.parent / "D5-物量对账报告.md"
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("写出 %s" % out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
